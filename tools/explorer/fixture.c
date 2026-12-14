/* Build the explorer's fixture index and dump the values the frontend must
 * reproduce, so tools/explorer/test_parser.mjs can check the JavaScript parser
 * and query trace against the C engine instead of against itself.
 *
 * usage: pidx-fixture <index_path> <json_path>
 */
#define _POSIX_C_SOURCE 200809L
#include "pidx.h"

#include <stdio.h>
#include <string.h>

static const char *kDocs[][2] = {
    {"src/alpha.rs", "engine compute_magic alpha beta\nloop runLoop beta\n"},
    {"src/beta.rs", "beta gamma alpha\ncompute_magic\n"},
    {"src/gamma.rs", "gamma gamma alpha beta engine\n"},
    {"src/delta.rs", "delta alpha\ncompute_magic beta gamma\n"},
    {"src/empty.rs", ""},
};

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: pidx-fixture <index_path> <json_path>\n");
        return 2;
    }
    pidx_builder *b = pidx_builder_new(0);
    if (!b)
        return 1;
    /* 80 generated docs so "hot" is a block-mode term (df > 64): the block
     * header, POSI and LIDX paths must be exercised, not only inline terms. */
    for (int d = 0; d < 80; d++) {
        char path[64], text[128];
        snprintf(path, sizeof path, "gen/doc%03d.rs", d);
        snprintf(text, sizeof text, "hot hot line%d\nvalue%d hot\n", d % 4,
                 d % 7);
        if (pidx_builder_add_doc(b, path, (uint32_t)strlen(path), NULL, 0, text,
                                 strlen(text), NULL) != PIDX_OK) {
            fprintf(stderr, "add_doc gen failed\n");
            return 1;
        }
    }
    for (size_t i = 0; i < sizeof kDocs / sizeof kDocs[0]; i++) {
        const char *text = kDocs[i][1];
        if (pidx_builder_add_doc(b, kDocs[i][0],
                                 (uint32_t)strlen(kDocs[i][0]), NULL, 0, text,
                                 strlen(text), NULL) != PIDX_OK) {
            fprintf(stderr, "add_doc failed\n");
            return 1;
        }
    }
    if (pidx_builder_finish(b, argv[1]) != PIDX_OK) {
        fprintf(stderr, "finish failed\n");
        return 1;
    }
    int err = 0;
    pidx_reader *r = pidx_open(argv[1], 0, &err);
    if (!r) {
        fprintf(stderr, "open failed %d\n", err);
        return 1;
    }
    FILE *out = fopen(argv[2], "w");
    if (!out)
        return 1;
    fprintf(out, "{\n  \"docs\": %llu,\n  \"terms\": %llu,\n  \"avg_len\": %.6f,\n",
            (unsigned long long)pidx_doc_count(r),
            (unsigned long long)pidx_term_count(r), pidx_avg_doc_len(r));
    fprintf(out, "  \"doc_paths\": [");
    for (uint64_t d = 0; d < pidx_doc_count(r); d++) {
        const char *path = NULL;
        uint32_t plen = 0, tlen = 0;
        pidx_doc(r, (uint32_t)d, &path, &plen, NULL, NULL, &tlen);
        fprintf(out, "%s\"%.*s\"", d ? ", " : "", (int)plen, path);
    }
    fprintf(out, "],\n  \"terms_sample\": [");
    {
        static const char *qs[] = {"alpha",  "beta",  "gamma", "delta",
                                   "compute_magic", "engine", "compute",
                                   "magic", "hot"};
        for (size_t i = 0; i < sizeof qs / sizeof qs[0]; i++) {
            uint32_t df = 0;
            pidx_term_df(r, qs[i], &df);
            fprintf(out, "%s{\"term\": \"%s\", \"df\": %u}", i ? ", " : "", qs[i],
                    df);
        }
    }
    fprintf(out, "],\n  \"queries\": [");
    {
        static const char *qs[] = {"alpha", "beta", "gamma", "compute_magic",
                                   "alpha beta", "compute_magic beta", "hot",
                                   "hot value3"};
        pidx_scratch *s = pidx_scratch_new();
        for (size_t i = 0; i < sizeof qs / sizeof qs[0]; i++) {
            pidx_hit hits[16];
            uint32_t n = 0;
            pidx_search(r, s, qs[i], 10, hits, &n);
            fprintf(out, "%s{\"q\": \"%s\", \"hits\": [", i ? ", " : "", qs[i]);
            for (uint32_t h = 0; h < n; h++)
                fprintf(out, "%s{\"docid\": %u, \"score\": %.9f}",
                        h ? ", " : "", hits[h].docid, (double)hits[h].score);
            fprintf(out, "]}");
        }
        pidx_scratch_free(s);
    }
    fprintf(out, "]\n}\n");
    fclose(out);
    pidx_close(r);
    printf("fixture: %s (%s)\n", argv[1], argv[2]);
    return 0;
}
