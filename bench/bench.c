/* pidx benchmark: synthetic code-like corpus (Zipf vocabulary),
 * build time / index size / query latency vs brute-force scan.
 * Deterministic seed; run on the bench host and record in
 * docs/benchmark.md with compiler + CPU identity. */
#define _POSIX_C_SOURCE 200809L
#include "pidx.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static uint64_t rng_state;
static uint32_t rnd(void) {
    rng_state = rng_state * 6364136223846793005ULL + 1442695040888963407ULL;
    return (uint32_t)(rng_state >> 33);
}

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

#define N_DOCS 20000
#define VOCAB 4096

static char vocab[VOCAB][32];

static void gen_vocab(void) {
    /* identifier-like terms with camel/snake mix */
    for (int i = 0; i < VOCAB; i++) {
        if (i % 3 == 0)
            snprintf(vocab[i], sizeof vocab[i], "term_%d", i);
        else if (i % 3 == 1)
            snprintf(vocab[i], sizeof vocab[i], "Term%d", i);
        else
            snprintf(vocab[i], sizeof vocab[i], "term%d", i);
    }
}

int main(void) {
    rng_state = 20261212;
    gen_vocab();
    const char *path = "/tmp/pidx-bench.pidx";

    /* pre-generate doc buffers */
    char **texts = (char **)calloc(N_DOCS, sizeof(char *));
    uint32_t *lens = (uint32_t *)calloc(N_DOCS, sizeof(uint32_t));
    size_t total_bytes = 0;
    for (int d = 0; d < N_DOCS; d++) {
        size_t cap = 16384;
        texts[d] = (char *)malloc(cap);
        size_t off = 0;
        int ntok = 200 + (int)(rnd() % 400);
        for (int t = 0; t < ntok; t++) {
            /* Zipf: exponent-skewed pick */
            uint32_t r = rnd() % 1000;
            uint32_t idx = (uint32_t)((double)VOCAB *
                                      pow((double)r / 1000.0, 2.0));
            if (idx >= VOCAB)
                idx = VOCAB - 1;
            int wn = snprintf(texts[d] + off, cap - off, "%s ",
                              vocab[idx]);
            if (wn < 0 || off + (size_t)wn >= cap)
                break;
            off += (size_t)wn;
        }
        texts[d][off] = '\0';
        lens[d] = (uint32_t)off;
        total_bytes += off;
    }

    /* brute-force token counts for the query terms (full views are the
     * vocab strings lowercased; queries use single lowercase terms) */
    struct { const char *term; } queries[] = {
        {"term_99"}, {"term100"}, {"term_3"}, {"term_999"},
    };

    double t0 = now_ms();
    pidx_builder *b = pidx_builder_new(0);
    char pbuf[64];
    for (int d = 0; d < N_DOCS; d++) {
        int pn = snprintf(pbuf, sizeof pbuf, "src/file%05d.rs", d);
        pidx_builder_add_doc(b, pbuf, (uint32_t)pn, NULL, 0, texts[d],
                             lens[d], NULL);
    }
    int frc = pidx_builder_finish(b, path);
    double t_build = now_ms() - t0;
    if (frc != PIDX_OK) {
        fprintf(stderr, "build failed %d\n", frc);
        return 1;
    }
    FILE *fp = fopen(path, "rb");
    long fsize = 0;
    if (fp) {
        fseek(fp, 0, SEEK_END);
        fsize = ftell(fp);
        fclose(fp);
    }

    int err = 0;
    pidx_reader *r = pidx_open(path, 0, &err);
    if (!r) {
        fprintf(stderr, "open failed %d\n", err);
        return 1;
    }
    pidx_scratch *s = pidx_scratch_new();

    printf("docs=%d corpus_bytes=%zu index_bytes=%ld build_ms=%.1f\n",
           N_DOCS, total_bytes, fsize, t_build);
    printf("terms=%llu avg_doc_len=%.1f\n",
           (unsigned long long)pidx_term_count(r), pidx_avg_doc_len(r));

    for (size_t qi = 0; qi < sizeof queries / sizeof queries[0]; qi++) {
        /* pidx latency: 200 iterations of top-10 */
        const int iters = 200;
        double tq = now_ms();
        uint32_t total_hits = 0;
        pidx_hit hits[16];
        for (int it = 0; it < iters; it++) {
            uint32_t n = 0;
            pidx_search(r, s, queries[qi].term, 10, hits, &n);
            total_hits += n;
        }
        double t_pidx = (now_ms() - tq) / iters * 1000.0; /* us/query */

        /* brute force: substring scan for the term in every doc */
        double tb = now_ms();
        uint64_t bf_hits = 0;
        int bf_iters = 20;
        for (int it = 0; it < bf_iters; it++) {
            bf_hits = 0;
            for (int d = 0; d < N_DOCS; d++)
                if (strstr(texts[d], queries[qi].term))
                    bf_hits++;
        }
        double t_bf = (now_ms() - tb) / bf_iters * 1000.0;

        printf("query=%-10s pidx_top10=%.1f us/query (hits=%u)  "
               "brute_scan=%.1f us/query (docs_matched=%llu)\n",
               queries[qi].term, t_pidx, total_hits / iters, t_bf,
               (unsigned long long)bf_hits);
    }

    /* AND query with pruning */
    {
        double tq = now_ms();
        pidx_hit hits[16];
        uint32_t n = 0;
        int iters = 200;
        for (int it = 0; it < iters; it++)
            pidx_search(r, s, "term100 term_99", 10, hits, &n);
        printf("query=%-16s pidx_top10=%.1f us/query (hits=%u)\n",
               "term100 term_99", (now_ms() - tq) / iters * 1000.0, n);
    }

    pidx_scratch_free(s);
    pidx_close(r);
    remove(path);
    for (int d = 0; d < N_DOCS; d++)
        free(texts[d]);
    free(texts);
    free(lens);
    return 0;
}
