/* pidx side of the Tantivy comparison: same corpus files, same
 * queries, same rounds/percentile protocol as bench/bench.c.
 * Usage: pidx_compare <corpus_dir> <out_json> */
#define _POSIX_C_SOURCE 200809L
#include "pidx.h"

#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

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
    double t0 = now_us();
    pidx_builder *b = pidx_builder_new(0);
    for (size_t i = 0; i < n_names; i++) {
        pidx_builder_add_doc(b, names[i], (uint32_t)strlen(names[i]), NULL, 0,
                             texts[i], lens[i], NULL);
    }
    if (pidx_builder_finish(b, index_path) != PIDX_OK) {
        fprintf(stderr, "build failed\n");
        return 1;
    }
    double build_s = (now_us() - t0) / 1e6;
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

    int err = 0;
    pidx_reader *r = pidx_open(index_path, 0, &err);
    if (!r)
        return 1;
    pidx_scratch *s = pidx_scratch_new();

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
    double *lat = (double *)malloc(sizeof(double) * ITERS);
    double *pooled = NULL;
    size_t pooled_cap = 0, pooled_n = 0;
    uint64_t digest = 1469598103934665603ULL;
    uint64_t tot_blocks_skipped = 0, tot_blocks_decoded = 0, tot_docs_scored = 0;
    if (auto_bench) {
        pooled_cap = (size_t)ROUNDS * ITERS * (size_t)n_queries;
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

    for (int qi = 0; qi < n_queries; qi++) {
        const char *q = queries[qi];
        double round_means[ROUNDS];
        uint64_t m_sum[6] = {0};
        uint32_t top10[10];
        uint32_t top10_n = 0;
        for (int round = 0; round < ROUNDS; round++) {
            double tr0 = now_us();
            for (int it = 0; it < ITERS; it++) {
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
                        for (uint32_t h = 0; h < top10_n; h++)
                            top10[h] = hits[h].docid;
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
            round_means[round] = (now_us() - tr0) / ITERS;
        }
        qsort(lat, ITERS, sizeof(double), cmp_double);
        double sorted_means[ROUNDS];
        memcpy(sorted_means, round_means, sizeof round_means);
        double med = median_of(sorted_means, ROUNDS);
        double devs[ROUNDS];
        for (int i = 0; i < ROUNDS; i++)
            devs[i] = fabs(round_means[i] - med);
        double mad = median_of(devs, ROUNDS);
        double rel_mad = med > 0 ? mad / med : 0.0;
        fprintf(out,
                "    {\"query\": \"%s\", \"p50_us\": %.2f, \"p95_us\": %.2f, \"p99_us\": %.2f, \"median_us\": %.2f, \"rel_mad\": %.4f, \"stable\": %s, \"top10\": [",
                q, percentile(lat, ITERS, 0.50), percentile(lat, ITERS, 0.95),
                percentile(lat, ITERS, 0.99), med, rel_mad,
                rel_mad <= 0.10 ? "true" : "false");
        for (uint32_t h = 0; h < top10_n; h++)
            fprintf(out, "%s%u", h ? "," : "", top10[h]);
        fprintf(out,
                "], \"metrics_per_query\": {\"blocks_seen\": %llu, \"blocks_skipped\": %llu, \"blocks_decoded\": %llu, \"postings_decoded\": %llu, \"docs_scored\": %llu, \"suffix_terms_built_total\": %llu}}%s\n",
                (unsigned long long)(m_sum[0] / (ROUNDS * ITERS)),
                (unsigned long long)(m_sum[1] / (ROUNDS * ITERS)),
                (unsigned long long)(m_sum[2] / (ROUNDS * ITERS)),
                (unsigned long long)(m_sum[3] / (ROUNDS * ITERS)),
                (unsigned long long)(m_sum[4] / (ROUNDS * ITERS)),
                (unsigned long long)m_sum[5],
                qi + 1 < n_queries ? "," : "");
        tot_blocks_skipped += m_sum[1];
        tot_blocks_decoded += m_sum[3];
        tot_docs_scored += m_sum[4];
        for (uint32_t h = 0; h < top10_n; h++) {
            digest ^= (uint64_t)top10[h] + 0x9e3779b97f4a7c15ULL +
                      (digest << 6) + (digest >> 2);
        }
        digest ^= 0xff00ULL + (uint64_t)top10_n;
    }
    fprintf(out, "  ]\n}\n");
    fclose(out);
    printf("pidx build=%.2fs bytes=%ld open=%.1fus -> %s\n", build_s, fsize,
           open_median_us, out_path);

    if (auto_bench && pooled && pooled_n) {
        qsort(pooled, pooled_n, sizeof(double), cmp_double);
        uint64_t ops = (uint64_t)ROUNDS * ITERS * (uint64_t)n_queries;
        printf("{\"schema_version\":1,\"operations\":%llu,\"errors\":0,\"result_digest\":\"%016llx\",\"latency_ms\":{\"p50\":%.4f,\"p95\":%.4f,\"p99\":%.4f,\"p999\":%.4f},\"metadata\":{\"build_seconds\":%.3f,\"index_bytes\":%ld,\"blocks_skipped\":%llu,\"blocks_decoded\":%llu,\"docs_scored\":%llu,\"compiler\":\"%s\",\"git_rev\":\"%s\"}}\n",
               (unsigned long long)ops,
               (unsigned long long)digest,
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
    free(pooled);
    free(lat);
    pidx_scratch_free(s);
    pidx_close(r);
    remove(index_path);
    for (size_t i = 0; i < n_names; i++) {
        free(names[i]);
        free(texts[i]);
    }
    free(names);
    free(texts);
    free(lens);
    return 0;
}
