/* pidx side of the Tantivy comparison: same corpus files, same
 * queries, same rounds/percentile protocol as bench/bench.c.
 * Usage: pidx_compare <corpus_dir> <out_json> */
#define _POSIX_C_SOURCE 200809L
#include "pidx.h"
#include "sampler.h"

#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>


/* Minimal SHA-256 (FIPS 180-4) for the auto-bench result digest. */
#include <stdint.h>
typedef struct { uint32_t h[8]; uint64_t len; uint8_t buf[64]; } sha256_t;
static const uint32_t K256[64] = {
 0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
 0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
 0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
 0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
 0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
 0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
 0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
 0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};
#define R256(x,y,z) (((x)>>(y))|((x)<<(32-(y))))
#define RR(x,n) (R256(x,n,0))
static void sha256_block(sha256_t *c, const uint8_t *p) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++)
        w[i] = ((uint32_t)p[i*4] << 24) | ((uint32_t)p[i*4+1] << 16) |
               ((uint32_t)p[i*4+2] << 8) | p[i*4+3];
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = RR(w[i-15],7) ^ RR(w[i-15],18) ^ (w[i-15] >> 3);
        uint32_t s1 = RR(w[i-2],17) ^ RR(w[i-2],19) ^ (w[i-2] >> 10);
        w[i] = w[i-16] + s0 + w[i-7] + s1;
    }
    uint32_t a=c->h[0],b=c->h[1],cc=c->h[2],d=c->h[3],e=c->h[4],f=c->h[5],g=c->h[6],h=c->h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = RR(e,6) ^ RR(e,11) ^ RR(e,25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t t1 = h + S1 + ch + K256[i] + w[i];
        uint32_t S0 = RR(a,2) ^ RR(a,13) ^ RR(a,22);
        uint32_t mj = (a & b) ^ (a & cc) ^ (b & cc);
        uint32_t t2 = S0 + mj;
        h=g; g=f; f=e; e=d+t1; d=cc; cc=b; b=a; a=t1+t2;
    }
    c->h[0]+=a;c->h[1]+=b;c->h[2]+=cc;c->h[3]+=d;c->h[4]+=e;c->h[5]+=f;c->h[6]+=g;c->h[7]+=h;
}
static void sha256_init(sha256_t *c) {
    static const uint32_t iv[8] = {0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,
                                   0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
    memcpy(c->h, iv, sizeof iv);
    c->len = 0;
}
static void sha256_add(sha256_t *c, const uint8_t *data, size_t n) {
    while (n) {
        size_t take = 64 - (size_t)(c->len & 63);
        if (take > n) take = n;
        memcpy(c->buf + (c->len & 63), data, take);
        c->len += take;
        data += take;
        n -= take;
        if ((c->len & 63) == 0)
            sha256_block(c, c->buf);
    }
}
static void sha256_done(sha256_t *c, uint8_t out[32]) {
    uint64_t bits = c->len * 8;
    uint8_t pad = 0x80;
    sha256_add(c, &pad, 1);
    uint8_t zero = 0;
    while ((c->len & 63) != 56)
        sha256_add(c, &zero, 1);
    uint8_t lb[8];
    for (int i = 0; i < 8; i++)
        lb[i] = (uint8_t)(bits >> (56 - 8*i));
    /* feed length without counting it into bits: manual block feed */
    memcpy(c->buf + 56, lb, 8);
    sha256_block(c, c->buf);
    for (int i = 0; i < 8; i++) {
        out[i*4] = (uint8_t)(c->h[i] >> 24);
        out[i*4+1] = (uint8_t)(c->h[i] >> 16);
        out[i*4+2] = (uint8_t)(c->h[i] >> 8);
        out[i*4+3] = (uint8_t)c->h[i];
    }
}

static double now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e6 + (double)ts.tv_nsec / 1e3;
}

static int cmp_double(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

static double median_of(double *v, int n) {
    qsort(v, (size_t)n, sizeof(double), cmp_double);
    return n % 2 ? v[n / 2] : 0.5 * (v[n / 2 - 1] + v[n / 2]);
}

static double percentile(double *sorted, int n, double p) {
    double rank = p * (double)(n - 1);
    int lo = (int)rank;
    int hi = lo + 1 < n ? lo + 1 : lo;
    double frac = rank - (double)lo;
    return sorted[lo] * (1.0 - frac) + sorted[hi] * frac;
}


/* Query-term identity for the alignment gate. Replicates the v0.23 query
 * path (token chars, lowercase ASCII, dedupe, 2..64 bytes) so the receipt
 * carries the exact term set and df the engine will use. The replica is
 * cross-checked against the engine's own terms_resolved metric: a mismatch
 * marks the row unaligned rather than silently comparing different work. */
static uint32_t align_query_terms(const char *q, char terms[][65], uint32_t cap,
                                  uint32_t *lens) {
    uint32_t n = 0;
    size_t i = 0, qlen = strlen(q);
    while (i < qlen && n < cap) {
        unsigned char c = (unsigned char)q[i];
        int tok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '_' || c >= 0x80;
        if (!tok) {
            i++;
            continue;
        }
        size_t start = i;
        while (i < qlen) {
            unsigned char d = (unsigned char)q[i];
            int tk = (d >= 'a' && d <= 'z') || (d >= 'A' && d <= 'Z') ||
                     (d >= '0' && d <= '9') || d == '_' || d >= 0x80;
            if (!tk)
                break;
            i++;
        }
        size_t len = i - start;
        if (len < 2 || len > 64)
            continue;
        char low[65];
        for (size_t x = 0; x < len; x++) {
            char ch = q[start + x];
            low[x] = (ch >= 'A' && ch <= 'Z') ? (char)(ch - 'A' + 'a') : ch;
        }
        low[len] = '\0';
        int dup = 0;
        for (uint32_t t = 0; t < n; t++)
            if (lens[t] == len && memcmp(terms[t], low, len) == 0)
                dup = 1;
        if (dup)
            continue;
        memcpy(terms[n], low, len + 1);
        lens[n] = (uint32_t)len;
        n++;
    }
    return n;
}

static int cmp_str(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static char *read_all(const char *path, size_t *len_out) {
    FILE *fp = fopen(path, "rb");
    if (!fp)
        return NULL;
    size_t cap = 1 << 16, len = 0;
    char *buf = (char *)malloc(cap);
    size_t n;
    while ((n = fread(buf + len, 1, cap - len, fp)) > 0) {
        len += n;
        if (len == cap) {
            cap *= 2;
            buf = (char *)realloc(buf, cap);
        }
    }
    fclose(fp);
    *len_out = len;
    return buf;
}

#define ROUNDS 3
#define ITERS 200

#ifndef PIDX_GIT_REV
#define PIDX_GIT_REV "unknown"
#endif

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: pidx_compare <corpus_dir> <out_json> [--auto-bench]\n");
        return 2;
    }
    int auto_bench = (argc > 3 && strcmp(argv[3], "--auto-bench") == 0);
    const char *dir = argv[1];
    const char *out_path = argv[2];

    DIR *dp = opendir(dir);
    if (!dp) {
        perror("opendir");
        return 1;
    }
    char **names = NULL;
    size_t n_names = 0, cap_names = 0;
    struct dirent *ent;
    while ((ent = readdir(dp)) != NULL) {
        size_t l = strlen(ent->d_name);
        if (l < 4 || strcmp(ent->d_name + l - 4, ".txt") != 0)
            continue;
        if (n_names == cap_names) {
            cap_names = cap_names ? cap_names * 2 : 1024;
            names = (char **)realloc(names, cap_names * sizeof(char *));
        }
        names[n_names++] = strdup(ent->d_name);
    }
    closedir(dp);
    qsort(names, n_names, sizeof(char *), cmp_str);

    char **texts = (char **)calloc(n_names, sizeof(char *));
    size_t *lens = (size_t *)calloc(n_names, sizeof(size_t));
    size_t total_bytes = 0;
    for (size_t i = 0; i < n_names; i++) {
        char path[1100];
        snprintf(path, sizeof path, "%s/%s", dir, names[i]);
        texts[i] = read_all(path, &lens[i]);
        total_bytes += lens[i];
    }

    const char *index_path = "/tmp/pidx-compare.pidx";
    const char *env_index = getenv("PIDX_INDEX_PATH");
    if (env_index)
        index_path = env_index;
    int skip_build = getenv("PIDX_SKIP_BUILD") != NULL;
    double t0 = now_us();
    if (!skip_build) {
        pidx_builder *b = pidx_builder_new(0);
        for (size_t i = 0; i < n_names; i++) {
            pidx_builder_add_doc(b, names[i], (uint32_t)strlen(names[i]), NULL,
                                 0, texts[i], lens[i], NULL);
        }
        if (pidx_builder_finish(b, index_path) != PIDX_OK) {
            fprintf(stderr, "build failed\n");
            return 1;
        }
    }
    double build_s = (now_us() - t0) / 1e6;
    if (getenv("PIDX_DEBUG_PHASES")) fprintf(stderr, "phase: built %.2fs\n", build_s);
    FILE *fp = fopen(index_path, "rb");
    long fsize = 0;
    if (fp) {
        fseek(fp, 0, SEEK_END);
        fsize = ftell(fp);
        fclose(fp);
    }

    double open_times[5];
    for (int i = 0; i < 5; i++) {
        double to = now_us();
        int err = 0;
        pidx_reader *rr = pidx_open(index_path, 0, &err);
        if (!rr)
            return 1;
        open_times[i] = now_us() - to;
        pidx_close(rr);
    }
    double open_median_us = median_of(open_times, 5);

    const char *prof_path = getenv("PIDX_PROF");
    int err = 0;
    pidx_reader *r = pidx_open(index_path, 0, &err);
    if (!r)
        return 1;
    pidx_scratch *s = pidx_scratch_new();
    if (getenv("PIDX_DEBUG_PHASES")) fprintf(stderr, "phase: opened\n");

    static const char *default_queries[] = {"term_99", "term100", "term_3",
                                            "term_999", "term100 term_99"};
    static char file_queries[32][256];
    const char *queries[32];
    int n_queries = 5;
    for (int i = 0; i < 5; i++)
        queries[i] = default_queries[i];
    {
        char qpath[1100];
        snprintf(qpath, sizeof qpath, "%s/queries.txt", dir);
        FILE *qf = fopen(qpath, "r");
        if (qf) {
            int nq = 0;
            while (nq < 32 && fgets(file_queries[nq], sizeof file_queries[nq], qf)) {
                size_t l = strlen(file_queries[nq]);
                while (l && (file_queries[nq][l - 1] == '\n' || file_queries[nq][l - 1] == '\r'))
                    file_queries[nq][--l] = '\0';
                if (l) {
                    queries[nq] = file_queries[nq];
                    nq++;
                }
            }
            fclose(qf);
            if (nq)
                n_queries = nq;
        }
    }
    /* auto-bench mode: scale iterations so query latency dominates
     * wall duration (build is a fixed ~5-8s floor that would dilute
     * query-only optimizations below the margin gate). Same protocol
     * both arms; digest (top-10 lists) is iteration-invariant. */
    int iters = ITERS;
    if (auto_bench) {
        const char *ei = getenv("PIDX_BENCH_ITERS");
        iters = ei ? atoi(ei) : 1000;
        if (iters < ITERS)
            iters = ITERS;
    }
    double *lat = (double *)malloc(sizeof(double) * (size_t)iters);
    double *pooled = NULL;
    size_t pooled_cap = 0, pooled_n = 0;
    sha256_t digest_ctx;
    sha256_init(&digest_ctx);
    uint64_t tot_blocks_skipped = 0, tot_blocks_decoded = 0, tot_docs_scored = 0;
    int oracle_mismatches = 0;
    if (auto_bench) {
        pooled_cap = (size_t)ROUNDS * (size_t)iters * (size_t)n_queries;
        pooled = (double *)malloc(pooled_cap * sizeof(double));
    }

    FILE *out = fopen(out_path, "w");
    if (!out)
        return 1;
    fprintf(out, "{\n  \"engine\": \"pidx\",\n  \"docs\": %zu,\n  \"corpus_bytes\": %zu,\n",
            n_names, total_bytes);
    fprintf(out, "  \"build_seconds\": %.3f,\n  \"index_bytes\": %ld,\n", build_s,
            fsize);
    fprintf(out, "  \"open_median_us\": %.1f,\n", open_median_us);
    fprintf(out, "  \"terms\": %llu,\n", (unsigned long long)pidx_term_count(r));
    fprintf(out, "  \"queries\": [\n");

    if (prof_path)
        pxs_start(997); /* sample only the query phase */
    for (int qi = 0; qi < n_queries; qi++) {
        const char *q = queries[qi];
        if (getenv("PIDX_DEBUG_PHASES")) fprintf(stderr, "phase: query %s\n", q);
        double round_means[ROUNDS];
        uint64_t m_sum[6] = {0};
        uint32_t top10[10];
        uint32_t top10_n = 0;
        float top10_score[10];
        for (int round = 0; round < ROUNDS; round++) {
            double tr0 = now_us();
            for (int it = 0; it < iters; it++) {
                pidx_hit hits[16];
                uint32_t n = 0;
                double tq0 = now_us();
                pidx_search(r, s, q, 10, hits, &n);
                double tq1 = now_us();
                if (auto_bench && pooled && pooled_n < pooled_cap)
                    pooled[pooled_n++] = tq1 - tq0;
                if (round == 0) {
                    lat[it] = tq1 - tq0;
                    if (it == 0) {
                        top10_n = n < 10 ? n : 10;
                        for (uint32_t h = 0; h < top10_n; h++) {
                            top10[h] = hits[h].docid;
                            top10_score[h] = hits[h].score;
                        }
                    }
                }
                const pidx_query_metrics_t *m = pidx_scratch_metrics(s);
                m_sum[0] += m->blocks_seen;
                m_sum[1] += m->blocks_skipped;
                m_sum[2] += m->blocks_decoded;
                m_sum[3] += m->postings_decoded;
                m_sum[4] += m->docs_scored;
                m_sum[5] += m->suffix_terms_built;
            }
            round_means[round] = (now_us() - tr0) / iters;
        }
        qsort(lat, iters, sizeof(double), cmp_double);
        double sorted_means[ROUNDS];
        memcpy(sorted_means, round_means, sizeof round_means);
        double med = median_of(sorted_means, ROUNDS);
        double devs[ROUNDS];
        for (int i = 0; i < ROUNDS; i++)
            devs[i] = fabs(round_means[i] - med);
        double mad = median_of(devs, ROUNDS);
        double rel_mad = med > 0 ? mad / med : 0.0;
        /* Independent oracle: the exhaustive reference scan must
         * reproduce the fast path's top-10 (docid and float score). Two
         * pruning builds can agree on a digest while both are wrong
         * (v0.20.0), so digest equality alone is not a correctness
         * gate. A mismatch disqualifies this arm. */
        int oracle_ok = 0;
        uint32_t ref_n = 0;
        {
            pidx_hit ref_hits[16];
            if (pidx_search_reference(r, s, q, 10, ref_hits, &ref_n) ==
                PIDX_OK) {
                oracle_ok = ref_n == top10_n;
                for (uint32_t h = 0; oracle_ok && h < ref_n; h++)
                    if (ref_hits[h].docid != top10[h] ||
                        ref_hits[h].score != top10_score[h])
                        oracle_ok = 0;
            }
        }
        if (!oracle_ok) {
            oracle_mismatches++;
            fprintf(stderr,
                    "oracle mismatch: query=%s fast_n=%u ref_n=%u\n", q,
                    top10_n, ref_n);
        }
        char align_terms[32][65];
        uint32_t align_lens[32];
        uint32_t align_n = align_query_terms(q, align_terms, 32, align_lens);
        char term_json[2048];
        size_t tj = 0;
        term_json[0] = '\0';
        for (uint32_t at = 0; at < align_n; at++) {
            uint32_t df = 0;
            (void)pidx_term_df(r, align_terms[at], &df);
            tj += (size_t)snprintf(term_json + tj, sizeof term_json - tj,
                                   "%s{\"t\": \"%s\", \"df\": %u}", at ? ", " : "",
                                   align_terms[at], df);
            if (tj >= sizeof term_json - 64)
                break;
        }
        int terms_aligned =
            (uint64_t)align_n == pidx_scratch_metrics(s)->terms_resolved ? 1 : 0;
        fprintf(out,
                "    {\"query\": \"%s\", \"terms\": [%s], \"terms_aligned\": %s, \"p50_us\": %.2f, \"p95_us\": %.2f, \"p99_us\": %.2f, \"median_us\": %.2f, \"rel_mad\": %.4f, \"stable\": %s, \"oracle_match\": %s, \"top10\": [",
                q, term_json, terms_aligned ? "true" : "false",
                percentile(lat, iters, 0.50), percentile(lat, iters, 0.95),
                percentile(lat, iters, 0.99), med, rel_mad,
                rel_mad <= 0.10 ? "true" : "false",
                oracle_ok ? "true" : "false");
        for (uint32_t h = 0; h < top10_n; h++)
            fprintf(out, "%s%u", h ? "," : "", top10[h]);
        fprintf(out,
                "], \"metrics_per_query\": {\"blocks_seen\": %llu, \"blocks_skipped\": %llu, \"blocks_decoded\": %llu, \"postings_decoded\": %llu, \"docs_scored\": %llu, \"suffix_terms_built_total\": %llu}}%s\n",
                (unsigned long long)(m_sum[0] / (ROUNDS * iters)),
                (unsigned long long)(m_sum[1] / (ROUNDS * iters)),
                (unsigned long long)(m_sum[2] / (ROUNDS * iters)),
                (unsigned long long)(m_sum[3] / (ROUNDS * iters)),
                (unsigned long long)(m_sum[4] / (ROUNDS * iters)),
                (unsigned long long)m_sum[5],
                qi + 1 < n_queries ? "," : "");
        tot_blocks_skipped += m_sum[1];
        tot_blocks_decoded += m_sum[2];
        tot_docs_scored += m_sum[4];
        for (uint32_t h = 0; h < top10_n; h++) {
            uint8_t le[4] = {(uint8_t)top10[h], (uint8_t)(top10[h] >> 8),
                             (uint8_t)(top10[h] >> 16), (uint8_t)(top10[h] >> 24)};
            sha256_add(&digest_ctx, le, 4);
        }
        sha256_add(&digest_ctx, (const uint8_t *)"\n", 1);
    }
    fprintf(out, "  ]\n}\n");
    fclose(out);
    printf("pidx build=%.2fs bytes=%ld open=%.1fus -> %s\n", build_s, fsize,
           open_median_us, out_path);

    if (auto_bench && pooled && pooled_n) {
        qsort(pooled, pooled_n, sizeof(double), cmp_double);
        uint64_t ops = (uint64_t)ROUNDS * (uint64_t)iters * (uint64_t)n_queries;
        uint8_t digest_bytes[32];
        char digest_hex[65];
        sha256_done(&digest_ctx, digest_bytes);
        for (int i = 0; i < 32; i++)
            snprintf(digest_hex + i * 2, 3, "%02x", digest_bytes[i]);
        printf("{\"schema_version\":1,\"operations\":%llu,\"errors\":0,\"result_digest\":\"%s\",\"latency_ms\":{\"p50\":%.4f,\"p95\":%.4f,\"p99\":%.4f,\"p999\":%.4f},\"metadata\":{\"build_seconds\":%.3f,\"index_bytes\":%ld,\"blocks_skipped\":%llu,\"blocks_decoded\":%llu,\"docs_scored\":%llu,\"compiler\":\"%s\",\"git_rev\":\"%s\"}}\n",
               (unsigned long long)ops,
               digest_hex,
               percentile(pooled, (int)pooled_n, 0.50) / 1000.0,
               percentile(pooled, (int)pooled_n, 0.95) / 1000.0,
               percentile(pooled, (int)pooled_n, 0.99) / 1000.0,
               percentile(pooled, (int)pooled_n, 0.999) / 1000.0,
               build_s, fsize,
               (unsigned long long)tot_blocks_skipped,
               (unsigned long long)tot_blocks_decoded,
               (unsigned long long)tot_docs_scored,
               __VERSION__, PIDX_GIT_REV);
    }
    if (prof_path) {
        pxs_stop();
        pxs_dump(prof_path);
    }
    free(pooled);
    free(lat);
    pidx_scratch_free(s);
    pidx_close(r);
    if (!skip_build && !env_index)
        remove(index_path);
    for (size_t i = 0; i < n_names; i++) {
        free(names[i]);
        free(texts[i]);
    }
    free(names);
    free(texts);
    free(lens);
    if (oracle_mismatches) {
        fprintf(stderr, "oracle gate failed on %d quer%s\n", oracle_mismatches,
                oracle_mismatches == 1 ? "y" : "ies");
        return 3;
    }
    return 0;
}
