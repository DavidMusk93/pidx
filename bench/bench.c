/* pidx benchmark with an auto-bench-style receipt.
 *
 * Contract (docs/benchmark.md): identity-bound (git rev, compiler,
 * CPU, corpus seed + content digest), >=3 measurement rounds with
 * median + relative MAD stability reporting, per-query latency
 * percentiles, and library-reported counters (pidx_query_metrics_t)
 * as required metadata. The JSON receipt is the evidence; the
 * Markdown report in docs/benchmark.md is rendered from it and
 * never recomputed.
 */
#define _POSIX_C_SOURCE 200809L
#include "pidx.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifndef PIDX_GIT_REV
#define PIDX_GIT_REV "unknown"
#endif

static uint64_t rng_state;
static uint32_t rnd(void) {
    rng_state = rng_state * 6364136223846793005ULL + 1442695040888963407ULL;
    return (uint32_t)(rng_state >> 33);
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
    /* sorted ascending, n >= 1 */
    double rank = p * (double)(n - 1);
    int lo = (int)rank;
    int hi = lo + 1 < n ? lo + 1 : lo;
    double frac = rank - (double)lo;
    return sorted[lo] * (1.0 - frac) + sorted[hi] * frac;
}

static uint64_t fnv1a(const char *data, size_t len, uint64_t h) {
    for (size_t i = 0; i < len; i++) {
        h ^= (unsigned char)data[i];
        h *= 1099511628211ULL;
    }
    return h;
}

#define N_DOCS 20000
#define VOCAB 4096
#define ROUNDS 3
#define ITERS 200

static char vocab[VOCAB][32];

static void gen_vocab(void) {
    for (int i = 0; i < VOCAB; i++) {
        if (i % 3 == 0)
            snprintf(vocab[i], sizeof vocab[i], "term_%d", i);
        else if (i % 3 == 1)
            snprintf(vocab[i], sizeof vocab[i], "Term%d", i);
        else
            snprintf(vocab[i], sizeof vocab[i], "term%d", i);
    }
}

static void cpu_model(char *out, size_t cap) {
    out[0] = '\0';
    FILE *fp = fopen("/proc/cpuinfo", "r");
    if (!fp)
        return;
    char line[256];
    while (fgets(line, sizeof line, fp)) {
        if (strncmp(line, "model name", 10) == 0) {
            const char *colon = strchr(line, ':');
            if (colon) {
                colon++;
                while (*colon == ' ')
                    colon++;
                char tmp[128];
                snprintf(tmp, sizeof tmp, "%s", colon);
                size_t n = strlen(tmp);
                while (n && (tmp[n - 1] == '\n' || tmp[n - 1] == '\r'))
                    tmp[--n] = '\0';
                snprintf(out, cap, "%s", tmp);
            }
            break;
        }
    }
    fclose(fp);
}

typedef struct {
    const char *query;
    double p50_us, p95_us, p99_us;
    double median_us;     /* median of per-round means */
    double rel_mad;       /* MAD / median across rounds */
    int stable;
    uint64_t docs_matched_brute;
    double brute_median_us;
    pidx_query_metrics_t metrics_per_query;
    uint32_t hits_per_query;
    /* independent oracle gate (pidx_search_reference) */
    uint32_t top_n;
    uint32_t top_docids[10];
    float top_scores[10];
    int oracle_match;
    double reference_us;
    uint64_t oracle_docs_scored;
} qbench_t;

static int cmp_qbench(const void *a, const void *b) {
    return strcmp(((const qbench_t *)a)->query,
                  ((const qbench_t *)b)->query);
}

int main(int argc, char **argv) {
    const char *receipt_path =
        argc > 1 ? argv[1] : "docs/reports/benchmark-receipt.json";
    rng_state = 20261212;
    gen_vocab();
    const char *path = "/tmp/pidx-bench.pidx";

    char **texts = (char **)calloc(N_DOCS, sizeof(char *));
    uint32_t *lens = (uint32_t *)calloc(N_DOCS, sizeof(uint32_t));
    size_t total_bytes = 0;
    uint64_t corpus_hash = 1469598103934665603ULL;
    for (int d = 0; d < N_DOCS; d++) {
        size_t cap = 16384;
        texts[d] = (char *)malloc(cap);
        size_t off = 0;
        int ntok = 200 + (int)(rnd() % 400);
        for (int t = 0; t < ntok; t++) {
            uint32_t r = rnd() % 1000;
            uint32_t idx = (uint32_t)((double)VOCAB *
                                      pow((double)r / 1000.0, 2.0));
            if (idx >= VOCAB)
                idx = VOCAB - 1;
            int wn = snprintf(texts[d] + off, cap - off, "%s ", vocab[idx]);
            if (wn < 0 || off + (size_t)wn >= cap)
                break;
            off += (size_t)wn;
        }
        texts[d][off] = '\0';
        lens[d] = (uint32_t)off;
        total_bytes += off;
        corpus_hash = fnv1a(texts[d], off, corpus_hash);
    }

    double t0 = now_us();
    pidx_builder *b = pidx_builder_new(0);
    char pbuf[64];
    for (int d = 0; d < N_DOCS; d++) {
        int pn = snprintf(pbuf, sizeof pbuf, "src/file%05d.rs", d);
        pidx_builder_add_doc(b, pbuf, (uint32_t)pn, NULL, 0, texts[d],
                             lens[d], NULL);
    }
    int frc = pidx_builder_finish(b, path);
    double build_us = now_us() - t0;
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

    /* open latency: median of 5 cold opens (CRC verified, suffix lazy) */
    double open_times[5];
    for (int i = 0; i < 5; i++) {
        double to = now_us();
        int err = 0;
        pidx_reader *rr = pidx_open(path, 0, &err);
        if (!rr) {
            fprintf(stderr, "open failed %d\n", err);
            return 1;
        }
        open_times[i] = now_us() - to;
        pidx_close(rr);
    }
    double open_median_us = median_of(open_times, 5);

    int err = 0;
    pidx_reader *r = pidx_open(path, 0, &err);
    if (!r) {
        fprintf(stderr, "open failed %d\n", err);
        return 1;
    }
    pidx_scratch *s = pidx_scratch_new();

    static const char *query_strs[] = {
        "term_99", "term100", "term_3", "term_999", "term100 term_99",
    };
    const int n_queries = (int)(sizeof query_strs / sizeof query_strs[0]);
    qbench_t *qb = (qbench_t *)calloc((size_t)n_queries, sizeof(qbench_t));
    double *lat = (double *)malloc(sizeof(double) * ITERS);
    int oracle_mismatches = 0;

    for (int qi = 0; qi < n_queries; qi++) {
        qbench_t *q = &qb[qi];
        q->query = query_strs[qi];
        double round_means[ROUNDS];
        pidx_hit hits[16];
        uint32_t hits_total = 0;
        uint64_t m_sum[7] = {0};
        for (int round = 0; round < ROUNDS; round++) {
            pidx_scratch_reset_metrics(s);
            double tr0 = now_us();
            for (int it = 0; it < ITERS; it++) {
                double tq0 = now_us();
                uint32_t n = 0;
                pidx_search(r, s, q->query, 10, hits, &n);
                double tq1 = now_us();
                if (round == 0)
                    lat[it] = tq1 - tq0;
                if (round == 0) {
                    hits_total = n;
                    if (it == 0) {
                        q->top_n = n < 10 ? n : 10;
                        for (uint32_t h = 0; h < q->top_n; h++) {
                            q->top_docids[h] = hits[h].docid;
                            q->top_scores[h] = hits[h].score;
                        }
                    }
                }
                /* metrics are per-search (reset inside pidx_search):
                 * accumulate per iteration */
                const pidx_query_metrics_t *m = pidx_scratch_metrics(s);
                m_sum[0] += m->terms_resolved;
                m_sum[1] += m->blocks_seen;
                m_sum[2] += m->blocks_skipped;
                m_sum[3] += m->blocks_decoded;
                m_sum[4] += m->postings_decoded;
                m_sum[5] += m->docs_scored;
                m_sum[6] += m->suffix_terms_built;
            }
            double tr1 = now_us();
            round_means[round] = (tr1 - tr0) / ITERS;
        }
        qsort(lat, ITERS, sizeof(double), cmp_double);
        q->p50_us = percentile(lat, ITERS, 0.50);
        q->p95_us = percentile(lat, ITERS, 0.95);
        q->p99_us = percentile(lat, ITERS, 0.99);
        double sorted_means[ROUNDS];
        memcpy(sorted_means, round_means, sizeof round_means);
        q->median_us = median_of(sorted_means, ROUNDS);
        double devs[ROUNDS];
        for (int i = 0; i < ROUNDS; i++)
            devs[i] = fabs(round_means[i] - q->median_us);
        double mad = median_of(devs, ROUNDS);
        q->rel_mad = q->median_us > 0 ? mad / q->median_us : 0.0;
        q->stable = q->rel_mad <= 0.10;
        q->hits_per_query = hits_total;
        q->metrics_per_query.terms_resolved = m_sum[0] / (ROUNDS * ITERS);
        q->metrics_per_query.blocks_seen = m_sum[1] / (ROUNDS * ITERS);
        q->metrics_per_query.blocks_skipped = m_sum[2] / (ROUNDS * ITERS);
        q->metrics_per_query.blocks_decoded = m_sum[3] / (ROUNDS * ITERS);
        q->metrics_per_query.postings_decoded = m_sum[4] / (ROUNDS * ITERS);
        q->metrics_per_query.docs_scored = m_sum[5] / (ROUNDS * ITERS);
        q->metrics_per_query.suffix_terms_built = m_sum[6];

        /* Independent oracle gate: the exhaustive reference scan must
         * reproduce the fast path's top-k exactly (docid and float
         * score). A mismatch is a pruning/ranking defect and fails the
         * run; digest equality between two pruning builds cannot see
         * that class of error (v0.20.0 shipped it). */
        {
            pidx_hit ref[16];
            uint32_t ref_n = 0;
            double to = now_us();
            int rrc = pidx_search_reference(r, s, q->query, 10, ref, &ref_n);
            q->reference_us = now_us() - to;
            q->oracle_docs_scored = rrc == PIDX_OK
                                        ? pidx_scratch_metrics(s)->docs_scored
                                        : 0;
            q->oracle_match = rrc == PIDX_OK && ref_n == q->top_n;
            for (uint32_t h = 0; q->oracle_match && h < ref_n; h++)
                if (ref[h].docid != q->top_docids[h] ||
                    ref[h].score != q->top_scores[h])
                    q->oracle_match = 0;
            if (!q->oracle_match)
                fprintf(stderr,
                        "oracle mismatch: query=%s fast_n=%u ref_n=%u rc=%d\n",
                        q->query, q->top_n, ref_n, rrc);
            if (!q->oracle_match)
                oracle_mismatches++;
        }

        /* brute-force substring scan, same rounds discipline */
        double bf_means[ROUNDS];
        for (int round = 0; round < ROUNDS; round++) {
            double tb0 = now_us();
            uint64_t hits_bf = 0;
            for (int it = 0; it < 20; it++) {
                hits_bf = 0;
                for (int d = 0; d < N_DOCS; d++)
                    if (strstr(texts[d], q->query))
                        hits_bf++;
            }
            bf_means[round] = (now_us() - tb0) / 20.0;
            q->docs_matched_brute = hits_bf;
        }
        q->brute_median_us = median_of(bf_means, ROUNDS);
    }
    free(lat);

    char cpu[128];
    cpu_model(cpu, sizeof cpu);
    double build_s = build_us / 1e6;
    double mbps = total_bytes / build_s / 1e6;

    printf("docs=%d corpus_bytes=%zu index_bytes=%ld build_s=%.2f (%.1f MB/s) open_median_us=%.1f\n",
           N_DOCS, total_bytes, fsize, build_s, mbps, open_median_us);
    qsort(qb, (size_t)n_queries, sizeof(qbench_t), cmp_qbench);
    for (int qi = 0; qi < n_queries; qi++) {
        qbench_t *q = &qb[qi];
        printf("query=%-16s p50=%.1fus p95=%.1fus p99=%.1fus median=%.1fus relMAD=%.3f stable=%d hits=%u brute=%.1fus matched=%llu skip=%llu/%llu dec=%llu scored=%llu oracle=%s ref=%.1fus\n",
               q->query, q->p50_us, q->p95_us, q->p99_us, q->median_us,
               q->rel_mad, q->stable, q->hits_per_query, q->brute_median_us,
               (unsigned long long)q->docs_matched_brute,
               (unsigned long long)q->metrics_per_query.blocks_skipped,
               (unsigned long long)q->metrics_per_query.blocks_seen,
               (unsigned long long)q->metrics_per_query.blocks_decoded,
               (unsigned long long)q->metrics_per_query.docs_scored,
               q->oracle_match ? "match" : "MISMATCH", q->reference_us);
    }

    FILE *out = fopen(receipt_path, "w");
    if (!out) {
        fprintf(stderr, "cannot write receipt %s\n", receipt_path);
        return 1;
    }
    fprintf(out, "{\n");
    fprintf(out, "  \"schema\": \"pidx-bench-receipt.v1\",\n");
    fprintf(out, "  \"candidate\": {\"name\": \"pidx\", \"git_rev\": \"%s\", \"compiler\": \"%s\"},\n",
            PIDX_GIT_REV, __VERSION__);
    fprintf(out, "  \"environment\": {\"cpu\": \"%s\", \"os\": \"linux-x86_64\"},\n", cpu);
    fprintf(out, "  \"corpus\": {\"seed\": 20261212, \"docs\": %d, \"bytes\": %zu, \"fnv1a64\": \"0x%016llx\", \"vocab\": %d, \"zipf_exponent\": 2.0},\n",
            N_DOCS, total_bytes, (unsigned long long)corpus_hash, VOCAB);
    fprintf(out, "  \"build\": {\"seconds\": %.3f, \"mb_per_s\": %.2f, \"index_bytes\": %ld, \"ratio\": %.4f},\n",
            build_s, mbps, fsize, fsize > 0 ? (double)fsize / (double)total_bytes : 0.0);
    fprintf(out, "  \"open\": {\"median_us\": %.1f, \"rounds\": 5, \"crc_verified\": true, \"suffix_lazy\": true},\n",
            open_median_us);
    fprintf(out, "  \"index\": {\"terms\": %llu, \"avg_doc_len\": %.2f},\n",
            (unsigned long long)pidx_term_count(r), pidx_avg_doc_len(r));
    fprintf(out, "  \"protocol\": {\"rounds\": %d, \"iters_per_round\": %d, \"topk\": 10, \"stability_gate_rel_mad_max\": 0.10},\n",
            ROUNDS, ITERS);
    fprintf(out, "  \"queries\": [\n");
    for (int qi = 0; qi < n_queries; qi++) {
        qbench_t *q = &qb[qi];
        const pidx_query_metrics_t *m = &q->metrics_per_query;
        fprintf(out,
                "    {\"query\": \"%s\", \"p50_us\": %.2f, \"p95_us\": %.2f, \"p99_us\": %.2f, \"median_us\": %.2f, \"rel_mad\": %.4f, \"stable\": %s, \"hits\": %u, \"brute_scan_us\": %.2f, \"docs_matched_brute\": %llu, \"oracle\": {\"match\": %s, \"reference_us\": %.2f, \"reference_docs_scored\": %llu}, \"metrics_per_query\": {\"terms_resolved\": %llu, \"blocks_seen\": %llu, \"blocks_skipped\": %llu, \"blocks_decoded\": %llu, \"postings_decoded\": %llu, \"docs_scored\": %llu, \"suffix_terms_built_total\": %llu}}%s\n",
                q->query, q->p50_us, q->p95_us, q->p99_us, q->median_us,
                q->rel_mad, q->stable ? "true" : "false", q->hits_per_query,
                q->brute_median_us,
                (unsigned long long)q->docs_matched_brute,
                q->oracle_match ? "true" : "false", q->reference_us,
                (unsigned long long)q->oracle_docs_scored,
                (unsigned long long)m->terms_resolved,
                (unsigned long long)m->blocks_seen,
                (unsigned long long)m->blocks_skipped,
                (unsigned long long)m->blocks_decoded,
                (unsigned long long)m->postings_decoded,
                (unsigned long long)m->docs_scored,
                (unsigned long long)m->suffix_terms_built,
                qi + 1 < n_queries ? "," : "");
    }
    fprintf(out, "  ],\n");
    fprintf(out,
            "  \"oracle_gate\": {\"reference_scan\": \"pidx_search_reference\", \"compared\": \"topk_docid_and_float_score\", \"all_match\": %s}\n}\n",
            oracle_mismatches == 0 ? "true" : "false");
    fclose(out);
    printf("receipt: %s\n", receipt_path);

    free(qb);
    pidx_scratch_free(s);
    pidx_close(r);
    remove(path);
    for (int d = 0; d < N_DOCS; d++)
        free(texts[d]);
    free(texts);
    free(lens);
    if (oracle_mismatches) {
        fprintf(stderr, "oracle gate failed on %d quer%s\n",
                oracle_mismatches, oracle_mismatches == 1 ? "y" : "ies");
        return 2;
    }
    return 0;
}
