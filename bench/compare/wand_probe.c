/* Pruning headroom probe (harness, not a serving path).
 *
 * Answers one question before any block-max WAND work is written: for a
 * given query, how many of the intersection documents could a *provably
 * sound* per-document upper bound skip?
 *
 * The bound used is the one the on-disk format already stores: for every
 * posting block, `max_norm` = the largest BM25 length-normalized tf in that
 * block. For a candidate doc d, with block b_t(d) holding the term's posting:
 *
 *     bound(d) = sum_t idf_t * max_norm_t(b_t(d))   >=   score(d)
 *
 * Simulation: visit intersection docs in ascending docid (the engine's
 * order, so the tie-break rule is unchanged), maintain the exact top-k, and
 * count a doc as skippable when bound(d) <= theta, where theta is the k-th
 * best exact score seen so far. Docs whose bound cannot be computed (inline
 * postings, no stored bound) are never counted as skippable.
 *
 * Usage: pidx-wand-probe <index.pidx> "<query>" [k]
 */
#define _POSIX_C_SOURCE 200809L
#include "pidx.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_TERMS 8
#define MAX_BLOCKS 65536
#define MAX_OCCS 64

static int is_tok(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_' || c >= 0x80;
}

/* Raw-token query terms: the v0.23 query rule. */
static uint32_t query_terms(const char *q, char out[MAX_TERMS][65]) {
    uint32_t n = 0;
    size_t i = 0, len = strlen(q);
    while (i < len && n < MAX_TERMS) {
        if (!is_tok((unsigned char)q[i])) {
            i++;
            continue;
        }
        size_t start = i;
        while (i < len && is_tok((unsigned char)q[i]))
            i++;
        size_t tl = i - start;
        if (tl < 2 || tl > 64)
            continue;
        char low[65];
        for (size_t x = 0; x < tl; x++) {
            char c = q[start + x];
            low[x] = (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
        }
        low[tl] = '\0';
        int dup = 0;
        for (uint32_t t = 0; t < n; t++)
            if (strcmp(out[t], low) == 0)
                dup = 1;
        if (dup)
            continue;
        memcpy(out[n], low, tl + 1);
        n++;
    }
    return n;
}

typedef struct {
    uint32_t docid;
    double score;
} cand_t;

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: pidx-wand-probe <index.pidx> \"<query>\" [k]\n");
        return 2;
    }
    uint32_t k = argc > 3 ? (uint32_t)atoi(argv[3]) : 10;
    if (k == 0)
        k = 10;

    char terms[MAX_TERMS][65];
    uint32_t n_terms = query_terms(argv[2], terms);
    if (n_terms == 0) {
        fprintf(stderr, "probe: query resolved to no terms\n");
        return 2;
    }

    int err = 0;
    pidx_reader *r = pidx_open(argv[1], 0, &err);
    if (!r) {
        fprintf(stderr, "probe: open failed %d\n", err);
        return 1;
    }
    double ndocs = (double)pidx_doc_count(r);
    double avg = pidx_avg_doc_len(r);

    typedef struct {
        char term[65];
        uint32_t df;
        double idf;
        pidx_block_info *blocks;
        uint32_t n_blocks;
    } term_t;
    term_t t[MAX_TERMS];
    memset(t, 0, sizeof t);
    for (uint32_t i = 0; i < n_terms; i++) {
        memcpy(t[i].term, terms[i], sizeof t[i].term);
        t[i].term[sizeof t[i].term - 1] = '\0';
        if (pidx_term_df(r, t[i].term, &t[i].df) != 0 || t[i].df == 0) {
            fprintf(stderr, "probe: term %s absent\n", t[i].term);
            return 1;
        }
        double df = (double)t[i].df;
        t[i].idf = log(1.0 + (ndocs - df + 0.5) / (df + 0.5));
        t[i].blocks = (pidx_block_info *)calloc(MAX_BLOCKS, sizeof(pidx_block_info));
        if (!t[i].blocks) {
            fprintf(stderr, "probe: nomem\n");
            return 1;
        }
        int rc = pidx_term_blocks(r, t[i].term, t[i].blocks, MAX_BLOCKS,
                                  &t[i].n_blocks);
        if (rc != PIDX_OK) {
            fprintf(stderr, "probe: blocks for %s rc=%d (%u blocks need a bigger cap)\n",
                    t[i].term, rc, t[i].n_blocks);
            return 1;
        }
    }

    pidx_scratch *s = pidx_scratch_new();
    uint32_t *seqs = (uint32_t *)malloc(sizeof(uint32_t) * MAX_OCCS);
    uint32_t *lines = (uint32_t *)malloc(sizeof(uint32_t) * MAX_OCCS);
    cand_t *top = (cand_t *)calloc(k, sizeof(cand_t));
    if (!s || !seqs || !lines || !top) {
        fprintf(stderr, "probe: nomem\n");
        return 1;
    }

    uint64_t candidates = 0, skippable = 0, above = 0;
    double bound_sum_ratio = 0.0;
    uint32_t n_filled = 0;
    double theta = -1.0;

    for (uint32_t d = 0; d < (uint32_t)ndocs; d++) {
        const char *path = NULL;
        uint32_t plat = 0, tok_len = 0;
        if (pidx_doc(r, d, &path, &plat, NULL, NULL, &tok_len) != PIDX_OK)
            continue;
        double score = 0.0, bound = 0.0;
        int all = 1, boundable = 1;
        for (uint32_t i = 0; i < n_terms; i++) {
            uint32_t n_occ = 0;
            if (pidx_doc_term_occs(r, s, t[i].term, d, seqs, lines, MAX_OCCS,
                                   &n_occ) != PIDX_OK ||
                n_occ == 0) {
                all = 0;
                break;
            }
            double f = (double)n_occ;
            double dl = tok_len ? (double)tok_len : 1.0;
            double k_norm = 1.2 * (0.25 + 0.75 * dl / (avg > 0 ? avg : 1.0));
            score += t[i].idf * (f * 2.2) / (f + k_norm);

            /* block containing this doc's posting */
            uint32_t lo = 0, hi = t[i].n_blocks;
            while (lo < hi) {
                uint32_t mid = (lo + hi) / 2;
                if (t[i].blocks[mid].last_doc < d)
                    lo = mid + 1;
                else
                    hi = mid;
            }
            if (lo >= t[i].n_blocks || t[i].blocks[lo].first_doc > d ||
                t[i].blocks[lo].max_norm == 0.0f) {
                boundable = 0;
                bound = 0.0;
                break;
            }
            bound += t[i].idf * (double)t[i].blocks[lo].max_norm;
        }
        if (!all)
            continue;
        candidates++;
        if (n_filled >= k && boundable) {
            bound_sum_ratio += bound / (score > 0 ? score : 1e-12);
            if (bound <= theta) {
                skippable++;
                continue;
            }
        }
        if (n_filled >= k)
            above++;
        /* exact top-k maintenance, docid-ascending tie-break */
        cand_t cand = {d, score};
        uint32_t i;
        if (n_filled < k) {
            for (i = n_filled; i > 0 && (top[i - 1].score < cand.score ||
                                         (top[i - 1].score == cand.score &&
                                          top[i - 1].docid > cand.docid));
                 i--)
                top[i] = top[i - 1];
            top[i] = cand;
            n_filled++;
        } else {
            for (i = k; i > 0 && (top[i - 1].score < cand.score ||
                                  (top[i - 1].score == cand.score &&
                                   top[i - 1].docid > cand.docid));
                 i--)
                if (i < k)
                    top[i] = top[i - 1];
            if (i < k) {
                top[i] = cand;
            }
        }
        theta = top[k - 1].score;
    }

    printf("query=%s terms=%u candidates=%llu k=%u\n", argv[2], n_terms,
           (unsigned long long)candidates, k);
    printf("skippable_by_bound=%llu (%.1f%%) above_bound=%llu (%.1f%%) avg_bound_over_exact=%.2f\n",
           (unsigned long long)skippable,
           candidates ? 100.0 * (double)skippable / (double)candidates : 0.0,
           (unsigned long long)above,
           candidates ? 100.0 * (double)above / (double)candidates : 0.0,
           candidates ? bound_sum_ratio / (double)(candidates ? candidates : 1)
                      : 0.0);
    printf("top%u:", k);
    for (uint32_t i = 0; i < k && i < n_filled; i++)
        printf(" %u(%.4f)", top[i].docid, top[i].score);
    printf("\n");

    free(top);
    free(seqs);
    free(lines);
    pidx_scratch_free(s);
    for (uint32_t i = 0; i < n_terms; i++)
        free(t[i].blocks);
    pidx_close(r);
    return 0;
}
