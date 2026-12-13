/* pidx CLI: a directory of immutable snapshots + tombstone overlay.
 *
 * Collection model (see docs/format.md):
 *   <dir>/MANIFEST        text: snapshot file, ndocs, tokens, tombstone
 *   <dir>/snapshot.pidx   merged immutable index (postings compacted)
 *   <dir>/<segment>.pidx  transient segment during add, then merged
 *   <dir>/tomb.bin        delete bitmap over global docids (optional)
 *
 * add = build segment at docid_base=ndocs, merge2(snapshot, segment,
 *       tombstone) atomically publish, clear tombstone.
 * delete = O(1) tombstone bitmap update, effective immediately at
 *       query time, compacted away on the next add.
 */
#define _POSIX_C_SOURCE 200809L
#include "pidx.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct {
    char dir[1400];
    char snapshot[1400];
    int has_snapshot;
    uint64_t ndocs;
    uint64_t tokens;
    char tombstone[1400];
    int has_tombstone;
} manifest_t;

static void join_path(char *out, size_t cap, const char *dir,
                      const char *name) {
    size_t dlen = strlen(dir);
    size_t nlen = strlen(name);
    if (dlen + 1 + nlen + 1 > cap) {
        out[0] = '\0';
        return;
    }
    memcpy(out, dir, dlen);
    out[dlen] = '/';
    memcpy(out + dlen + 1, name, nlen + 1);
}

static int read_manifest(const char *dir, manifest_t *m) {
    memset(m, 0, sizeof *m);
    snprintf(m->dir, sizeof m->dir, "%s", dir);
    char path[1400];
    join_path(path, sizeof path, dir, "MANIFEST");
    FILE *fp = fopen(path, "r");
    if (!fp)
        return -1;
    char line[1200];
    int found_snap = 0;
    while (fgets(line, sizeof line, fp)) {
        char key[64], val[1024];
        if (sscanf(line, "%63s %1023s", key, val) != 2)
            continue;
        if (strcmp(key, "snapshot") == 0) {
            join_path(m->snapshot, sizeof m->snapshot, dir, val);
            m->has_snapshot = 1;
            found_snap = 1;
        } else if (strcmp(key, "ndocs") == 0) {
            m->ndocs = strtoull(val, NULL, 10);
        } else if (strcmp(key, "tokens") == 0) {
            m->tokens = strtoull(val, NULL, 10);
        } else if (strcmp(key, "tombstone") == 0) {
            join_path(m->tombstone, sizeof m->tombstone, dir, val);
            m->has_tombstone = 1;
        }
    }
    fclose(fp);
    (void)found_snap;
    return 0; /* manifest exists (possibly an empty collection) */
}

static int write_manifest(const manifest_t *m) {
    char path[1400], tmp[1500];
    join_path(path, sizeof path, m->dir, "MANIFEST");
    snprintf(tmp, sizeof tmp, "%s.tmp.%ld", path, (long)getpid());
    FILE *fp = fopen(tmp, "w");
    if (!fp)
        return -1;
    fprintf(fp, "PIDXCOLL1\n");
    if (m->has_snapshot)
        fprintf(fp, "snapshot snapshot.pidx\n");
    fprintf(fp, "ndocs %llu\n", (unsigned long long)m->ndocs);
    fprintf(fp, "tokens %llu\n", (unsigned long long)m->tokens);
    if (m->has_tombstone)
        fprintf(fp, "tombstone tomb.bin\n");
    if (fclose(fp) != 0)
        return -1;
    if (rename(tmp, path) != 0)
        return -1;
    return 0;
}

static int ensure_dir(const char *dir) {
    struct stat st;
    if (stat(dir, &st) == 0)
        return S_ISDIR(st.st_mode) ? 0 : -1;
    return mkdir(dir, 0755);
}

static char *read_file(const char *path, size_t *len_out) {
    FILE *fp = fopen(path, "rb");
    if (!fp)
        return NULL;
    size_t cap = 1 << 16, len = 0;
    char *buf = (char *)malloc(cap);
    if (!buf) {
        fclose(fp);
        return NULL;
    }
    size_t n;
    while ((n = fread(buf + len, 1, cap - len, fp)) > 0) {
        len += n;
        if (len == cap) {
            cap *= 2;
            char *np = (char *)realloc(buf, cap);
            if (!np) {
                free(buf);
                fclose(fp);
                return NULL;
            }
            buf = np;
        }
    }
    fclose(fp);
    *len_out = len;
    return buf;
}

static int is_binary(const char *data, size_t len) {
    size_t head = len < 4096 ? len : 4096;
    for (size_t i = 0; i < head; i++)
        if (data[i] == '\0')
            return 1;
    return 0;
}

static uint8_t *load_tombstone(const manifest_t *m, uint64_t ndocs,
                               size_t *nbytes_out) {
    size_t nbytes = (size_t)((ndocs + 7) / 8);
    uint8_t *bits = (uint8_t *)calloc(nbytes ? nbytes : 1, 1);
    if (!bits)
        return NULL;
    if (m->has_tombstone) {
        FILE *fp = fopen(m->tombstone, "rb");
        if (fp) {
            size_t got = fread(bits, 1, nbytes, fp);
            (void)got;
            fclose(fp);
        }
    }
    *nbytes_out = nbytes;
    return bits;
}

static int tomb_has(const uint8_t *bits, uint64_t docid) {
    return (bits[docid / 8] >> (docid % 8)) & 1u;
}

static uint64_t tomb_count(const uint8_t *bits, uint64_t ndocs) {
    uint64_t c = 0;
    for (uint64_t i = 0; i < ndocs; i++)
        if (tomb_has(bits, i))
            c++;
    return c;
}

static int cmd_init(const char *dir) {
    if (ensure_dir(dir) != 0) {
        fprintf(stderr, "cannot create dir %s\n", dir);
        return 1;
    }
    manifest_t m;
    if (read_manifest(dir, &m) == 0) {
        printf("already initialized: %s (ndocs=%llu)\n", dir,
               (unsigned long long)m.ndocs);
        return 0;
    }
    memset(&m, 0, sizeof m);
    snprintf(m.dir, sizeof m.dir, "%s", dir);
    if (write_manifest(&m) != 0) {
        fprintf(stderr, "cannot write manifest\n");
        return 1;
    }
    printf("initialized %s\n", dir);
    return 0;
}

static int cmd_add(const char *dir, int nfiles, char **files) {
    manifest_t m;
    if (read_manifest(dir, &m) != 0) {
        fprintf(stderr, "not a pidx collection: %s (run init first)\n", dir);
        return 1;
    }
    char segpath[1400], tmppath[1500];
    join_path(segpath, sizeof segpath, dir, "segment.tmp.pidx");
    pidx_builder *b = pidx_builder_new2(0, (uint32_t)m.ndocs);
    if (!b)
        return 1;
    uint64_t added = 0;
    int rc = 0;
    for (int i = 0; i < nfiles; i++) {
        size_t len = 0;
        char *data = read_file(files[i], &len);
        if (!data) {
            fprintf(stderr, "warning: cannot read %s, skipped\n", files[i]);
            continue;
        }
        if (len > (16u << 20) || is_binary(data, len)) {
            fprintf(stderr, "warning: skipping %s (binary or >16MiB)\n",
                    files[i]);
            free(data);
            continue;
        }
        uint32_t id = 0;
        rc = pidx_builder_add_doc(b, files[i], (uint32_t)strlen(files[i]),
                                  NULL, 0, data, len, &id);
        free(data);
        if (rc != PIDX_OK) {
            fprintf(stderr, "add_doc failed rc=%d\n", rc);
            break;
        }
        added++;
    }
    if (rc != PIDX_OK || added == 0) {
        pidx_builder_finish(b, segpath); /* frees builder */
        remove(segpath);
        fprintf(stderr, "no documents added\n");
        return 1;
    }
    if (pidx_builder_finish(b, segpath) != PIDX_OK) {
        fprintf(stderr, "segment build failed\n");
        return 1;
    }
    char snap_dest[1200];
    join_path(snap_dest, sizeof snap_dest, dir, "snapshot.pidx");
    snprintf(tmppath, sizeof tmppath, "%s.tmp.%ld", snap_dest, (long)getpid());
    if (!m.has_snapshot) {
        if (rename(segpath, snap_dest) != 0) {
            fprintf(stderr, "publish failed\n");
            return 1;
        }
    } else {
        const char *inputs[2];
        inputs[0] = m.snapshot;
        inputs[1] = segpath;
        const char *tomb = m.has_tombstone ? m.tombstone : NULL;
        if (pidx_merge2(inputs, 2, tomb, tmppath) != PIDX_OK) {
            fprintf(stderr, "merge failed\n");
            remove(segpath);
            return 1;
        }
        remove(segpath);
        if (rename(tmppath, snap_dest) != 0) {
            fprintf(stderr, "publish failed\n");
            return 1;
        }
        if (m.has_tombstone) {
            remove(m.tombstone);
            m.has_tombstone = 0;
        }
    }
    m.has_snapshot = 1;
    m.ndocs += added;
    /* refresh tokens from the published snapshot */
    {
        int err = 0;
        pidx_reader *r = pidx_open(snap_dest, PIDX_OPEN_FAST, &err);
        if (r) {
            m.tokens = (uint64_t)(pidx_avg_doc_len(r) *
                                  (double)pidx_doc_count(r));
            pidx_close(r);
        }
    }
    if (write_manifest(&m) != 0) {
        fprintf(stderr, "manifest update failed\n");
        return 1;
    }
    printf("added %llu docs (total %llu)\n", (unsigned long long)added,
           (unsigned long long)m.ndocs);
    return 0;
}

static int cmd_delete(const char *dir, int nids, char **ids) {
    manifest_t m;
    if (read_manifest(dir, &m) != 0 || !m.has_snapshot) {
        fprintf(stderr, "not a pidx collection: %s\n", dir);
        return 1;
    }
    size_t nbytes = 0;
    uint8_t *bits = load_tombstone(&m, m.ndocs, &nbytes);
    if (!bits)
        return 1;
    for (int i = 0; i < nids; i++) {
        uint64_t id = strtoull(ids[i], NULL, 10);
        if (id >= m.ndocs) {
            fprintf(stderr, "warning: docid %llu out of range, skipped\n",
                    (unsigned long long)id);
            continue;
        }
        bits[id / 8] = (uint8_t)(bits[id / 8] | (1u << (id % 8)));
    }
    char tomb[1400], tmp[1500];
    join_path(tomb, sizeof tomb, dir, "tomb.bin");
    snprintf(tmp, sizeof tmp, "%s.tmp.%ld", tomb, (long)getpid());
    FILE *fp = fopen(tmp, "wb");
    if (!fp) {
        free(bits);
        return 1;
    }
    fwrite(bits, 1, nbytes, fp);
    fclose(fp);
    free(bits);
    if (rename(tmp, tomb) != 0)
        return 1;
    m.has_tombstone = 1;
    snprintf(m.tombstone, sizeof m.tombstone, "%s", tomb);
    if (write_manifest(&m) != 0)
        return 1;
    printf("tombstone updated (ndocs=%llu)\n", (unsigned long long)m.ndocs);
    return 0;
}

static int cmd_query(const char *dir, const char *mode_s, uint32_t k,
                     const char *query) {
    manifest_t m;
    if (read_manifest(dir, &m) != 0 || !m.has_snapshot) {
        fprintf(stderr, "not a pidx collection: %s\n", dir);
        return 1;
    }
    int err = 0;
    pidx_reader *r = pidx_open(m.snapshot, 0, &err);
    if (!r) {
        fprintf(stderr, "open failed err=%d\n", err);
        return 1;
    }
    size_t nbytes = 0;
    uint8_t *bits = load_tombstone(&m, m.ndocs, &nbytes);
    int mode = PIDX_MODE_RANKED;
    if (strcmp(mode_s, "exact") == 0)
        mode = PIDX_MODE_EXACT;
    else if (strcmp(mode_s, "phrase") == 0)
        mode = PIDX_MODE_PHRASE;
    else if (strcmp(mode_s, "bm25") != 0) {
        fprintf(stderr, "unknown mode %s (bm25|exact|phrase)\n", mode_s);
        return 1;
    }
    uint32_t want = k * 4;
    if (want > 100000)
        want = 100000;
    pidx_hit *hits = (pidx_hit *)malloc(want * sizeof(pidx_hit));
    pidx_scratch *s = pidx_scratch_new();
    uint32_t n = 0;
    int rc = pidx_search_mode(r, s, query, mode, want, hits, &n);
    uint32_t printed = 0;
    if (rc == PIDX_OK) {
        for (uint32_t i = 0; i < n && printed < k; i++) {
            if (bits && tomb_has(bits, hits[i].docid))
                continue;
            const char *path = NULL;
            uint32_t plen = 0;
            if (pidx_doc(r, hits[i].docid, &path, &plen, NULL, NULL,
                         NULL) != PIDX_OK)
                continue;
            printf("%u\t%.4f\t%.*s\n", hits[i].docid,
                   (double)hits[i].score, (int)plen, path);
            printed++;
        }
    } else {
        fprintf(stderr, "search failed rc=%d\n", rc);
    }
    free(bits);
    free(hits);
    pidx_scratch_free(s);
    pidx_close(r);
    return rc == PIDX_OK ? 0 : 1;
}

static int cmd_stats(const char *dir) {
    manifest_t m;
    if (read_manifest(dir, &m) != 0) {
        fprintf(stderr, "not a pidx collection: %s\n", dir);
        return 1;
    }
    printf("docs_total %llu\n", (unsigned long long)m.ndocs);
    printf("tokens %llu\n", (unsigned long long)m.tokens);
    if (m.has_snapshot) {
        int err = 0;
        pidx_reader *r = pidx_open(m.snapshot, PIDX_OPEN_FAST, &err);
        if (r) {
            printf("terms %llu\n", (unsigned long long)pidx_term_count(r));
            printf("avg_doc_len %.2f\n", pidx_avg_doc_len(r));
            pidx_close(r);
        }
        struct stat st;
        if (stat(m.snapshot, &st) == 0)
            printf("snapshot_bytes %lld\n", (long long)st.st_size);
    }
    if (m.has_tombstone) {
        size_t nbytes = 0;
        uint8_t *bits = load_tombstone(&m, m.ndocs, &nbytes);
        if (bits) {
            printf("deleted %llu\n",
                   (unsigned long long)tomb_count(bits, m.ndocs));
            free(bits);
        }
    }
    return 0;
}

static int cmd_verify(const char *dir) {
    manifest_t m;
    if (read_manifest(dir, &m) != 0 || !m.has_snapshot) {
        fprintf(stderr, "not a pidx collection: %s\n", dir);
        return 1;
    }
    int err = 0;
    pidx_reader *r = pidx_open(m.snapshot, 0, &err); /* CRC verified */
    if (!r) {
        fprintf(stderr, "verify failed err=%d\n", err);
        return 1;
    }
    printf("ok docs=%llu terms=%llu\n",
           (unsigned long long)pidx_doc_count(r),
           (unsigned long long)pidx_term_count(r));
    pidx_close(r);
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr,
                "usage:\n"
                "  pidx init <dir>\n"
                "  pidx add <dir> <file...>\n"
                "  pidx delete <dir> <docid...>\n"
                "  pidx query <dir> <bm25|exact|phrase> <k> <query>\n"
                "  pidx stats <dir>\n"
                "  pidx verify <dir>\n");
        return 2;
    }
    const char *cmd = argv[1];
    const char *dir = argv[2];
    if (strcmp(cmd, "init") == 0)
        return cmd_init(dir);
    if (strcmp(cmd, "add") == 0) {
        if (argc < 4) {
            fprintf(stderr, "add needs at least one file\n");
            return 2;
        }
        return cmd_add(dir, argc - 3, argv + 3);
    }
    if (strcmp(cmd, "delete") == 0) {
        if (argc < 4) {
            fprintf(stderr, "delete needs at least one docid\n");
            return 2;
        }
        return cmd_delete(dir, argc - 3, argv + 3);
    }
    if (strcmp(cmd, "query") == 0) {
        if (argc < 6) {
            fprintf(stderr, "query needs <mode> <k> <query>\n");
            return 2;
        }
        /* join remaining argv with spaces */
        static char qbuf[4096];
        qbuf[0] = '\0';
        for (int i = 5; i < argc; i++) {
            if (i > 5)
                strncat(qbuf, " ", sizeof qbuf - strlen(qbuf) - 1);
            strncat(qbuf, argv[i], sizeof qbuf - strlen(qbuf) - 1);
        }
        return cmd_query(dir, argv[3], (uint32_t)strtoul(argv[4], NULL, 10),
                         qbuf);
    }
    if (strcmp(cmd, "stats") == 0)
        return cmd_stats(dir);
    if (strcmp(cmd, "verify") == 0)
        return cmd_verify(dir);
    fprintf(stderr, "unknown command %s\n", cmd);
    return 2;
}
