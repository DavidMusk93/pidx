/* Deterministic seeded tests for pidx + pgraph.
 *
 * Oracles are brute-force implementations in this file: BM25 top-k over
 * in-memory token counts, and CSR/CSC neighbor sets from the edge list.
 * The library must match the oracles exactly (including block-max
 * pruning decisions), for any seed.
 */
#define _POSIX_C_SOURCE 200809L
#include "pidx.h"
#include "pgraph.h"

#include <pthread.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;
#define CHECK(cond, msg)                                        \
    do {                                                        \
        if (!(cond)) {                                          \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__,       \
                    __LINE__, msg);                             \
            failures++;                                         \
        }                                                       \
    } while (0)

/* ------------------------------------------------------------ PRNG */

static uint64_t rng_state;
static uint32_t rnd(void) {
    rng_state = rng_state * 6364136223846793005ULL + 1442695040888963407ULL;
    return (uint32_t)(rng_state >> 33);
}
static uint32_t rnd_below(uint32_t n) { return n ? rnd() % n : 0; }

/* ------------------------------------------------------------ corpus */

#define MAX_DOCS 400
#define MAX_TOKENS_PER_DOC 400

static char doc_texts[MAX_DOCS][8192];
static char doc_paths[MAX_DOCS][64];
static uint32_t doc_lens[MAX_DOCS]; /* token length incl. views: computed by oracle tokenizer below is complex; instead oracle counts via the same rule implemented here in the test oracle */
static int n_docs;

/* Oracle tokenizer: mirrors pidx views (full/snake/camel), counting
 * term frequencies per doc into a small sorted table. */
typedef struct {
    char term[65];
    uint32_t tf;
} tf_entry_t;

static tf_entry_t oracle_tf[MAX_DOCS][2048];
static uint32_t oracle_tf_n[MAX_DOCS];
static uint32_t oracle_doc_len[MAX_DOCS];

static char px_low(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}
static int is_tok(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_' || c >= 0x80;
}

static uint32_t camel_starts_t(const char *s, size_t len, size_t *starts) {
    uint32_t n = 1;
    starts[0] = 0;
    for (size_t i = 1; i < len; i++) {
        unsigned char prev = (unsigned char)s[i - 1];
        unsigned char cur = (unsigned char)s[i];
        int next_lower = (i + 1 < len && s[i + 1] >= 'a' && s[i + 1] <= 'z');
        int boundary =
            (((prev >= 'a' && prev <= 'z') || (prev >= '0' && prev <= '9')) &&
             (cur >= 'A' && cur <= 'Z')) ||
            ((prev >= 'A' && prev <= 'Z') && (cur >= 'A' && cur <= 'Z') &&
             next_lower);
        if (boundary)
            starts[n++] = i;
    }
    return n;
}

static void oracle_add_term(int doc, const char *s, size_t len) {
    if (len < 2 || len > 64)
        return;
    for (uint32_t i = 0; i < oracle_tf_n[doc]; i++) {
        if (oracle_tf[doc][i].tf &&
            strlen(oracle_tf[doc][i].term) == len &&
            memcmp(oracle_tf[doc][i].term, s, len) == 0) {
            oracle_tf[doc][i].tf++;
            oracle_doc_len[doc]++;
            return;
        }
    }
    uint32_t slot = oracle_tf_n[doc]++;
    if (slot >= 2048)
        return;
    memcpy(oracle_tf[doc][slot].term, s, len);
    oracle_tf[doc][slot].term[len] = '\0';
    oracle_tf[doc][slot].tf = 1;
    oracle_doc_len[doc]++;
}

static void oracle_view(int doc, const char *raw, size_t start, size_t len) {
    char low[65];
    if (len > 64)
        len = 64;
    for (size_t i = 0; i < len; i++)
        low[i] = px_low(raw[start + i]);
    low[len] = '\0';
    oracle_add_term(doc, low, len);
}

static void oracle_tokenize_doc(int doc) {
    const char *text = doc_texts[doc];
    size_t len = strlen(text);
    size_t i = 0;
    while (i < len) {
        if (!is_tok((unsigned char)text[i])) {
            i++;
            continue;
        }
        size_t start = i;
        while (i < len && is_tok((unsigned char)text[i]))
            i++;
        size_t raw_len = i - start;
        const char *raw = text + start;
        oracle_view(doc, raw, 0, raw_len);
        /* snake parts */
        size_t j = 0;
        int first = 1;
        while (j <= raw_len) {
            size_t e = j;
            while (e < raw_len && raw[e] != '_')
                e++;
            int whole = first && e == raw_len;
            if (!whole && e > j)
                oracle_view(doc, raw, j, e - j);
            if (e > j) {
                size_t starts[66];
                uint32_t nseg = camel_starts_t(raw + j, e - j, starts);
                if (nseg > 1) {
                    for (uint32_t k = 0; k < nseg; k++) {
                        size_t ss = starts[k];
                        size_t se = (k + 1 < nseg) ? starts[k + 1] : (e - j);
                        oracle_view(doc, raw, j + ss, se - ss);
                    }
                }
            }
            first = 0;
            if (e >= raw_len)
                break;
            j = e + 1;
        }
    }
}

/* Brute-force BM25 top-k for a query string whose terms are already
 * single lowercase tokens (no views in oracle queries). */
static uint32_t oracle_df(const char *term) {
    uint32_t df = 0;
    for (int d = 0; d < n_docs; d++)
        for (uint32_t i = 0; i < oracle_tf_n[d]; i++)
            if (strcmp(oracle_tf[d][i].term, term) == 0) {
                df++;
                break;
            }
    return df;
}

static double oracle_avg_len(void) {
    double total = 0;
    for (int d = 0; d < n_docs; d++)
        total += oracle_doc_len[d];
    return n_docs ? total / n_docs : 0;
}

typedef struct {
    uint32_t docid;
    double score;
} oscored_t;

static int oscored_cmp(const void *a, const void *b) {
    const oscored_t *x = (const oscored_t *)a;
    const oscored_t *y = (const oscored_t *)b;
    if (x->score != y->score)
        return x->score > y->score ? -1 : 1;
    return x->docid < y->docid ? -1 : (x->docid > y->docid ? 1 : 0);
}

static uint32_t oracle_search(const char **terms, uint32_t n_terms, uint32_t k,
                              oscored_t *out) {
    double avg = oracle_avg_len();
    uint32_t found = 0;
    oscored_t scored[MAX_DOCS];
    uint32_t n_scored = 0;
    for (int d = 0; d < n_docs; d++) {
        double score = 0;
        int all = 1;
        for (uint32_t t = 0; t < n_terms; t++) {
            uint32_t tf = 0;
            for (uint32_t i = 0; i < oracle_tf_n[d]; i++)
                if (strcmp(oracle_tf[d][i].term, terms[t]) == 0)
                    tf = oracle_tf[d][i].tf;
            if (!tf) {
                all = 0;
                break;
            }
            double df = (double)oracle_df(terms[t]);
            double idf = log(1.0 + ((double)n_docs - df + 0.5) / (df + 0.5));
            double f = (double)tf;
            double dl = oracle_doc_len[d] ? oracle_doc_len[d] : 1;
            score += idf * (f * 2.2) / (f + 1.2 * (0.25 + 0.75 * dl / (avg > 0 ? avg : 1)));
        }
        if (all) {
            scored[n_scored].docid = (uint32_t)d;
            scored[n_scored].score = score;
            n_scored++;
        }
    }
    qsort(scored, n_scored, sizeof *scored, oscored_cmp);
    found = n_scored < k ? n_scored : k;
    memcpy(out, scored, found * sizeof *out);
    return found;
}

/* ------------------------------------------------------------ corpus gen */

static const char *vocab[] = {
    "compute_magic", "computeMagic", "Engine", "runLoop", "helper",
    "parse", "tokenize", "index", "inverted_index", "BM25Search",
    "xyzzy", "alpha", "beta", "gamma", "delta", "x",
    "HTTPRequest", "request_handler", "main", "fn", "let",
    "a", "ab", "very_long_term_name_that_goes_on", "CamelCaseWord",
};

static void gen_corpus(uint32_t seed, int docs) {
    rng_state = seed ? seed : 1;
    n_docs = docs;
    memset(oracle_tf_n, 0, sizeof oracle_tf_n);
    memset(oracle_doc_len, 0, sizeof oracle_doc_len);
    uint32_t nv = (uint32_t)(sizeof vocab / sizeof vocab[0]);
    for (int d = 0; d < docs; d++) {
        snprintf(doc_paths[d], sizeof doc_paths[d], "src/mod%03d.rs", d);
        int ntok = 20 + (int)rnd_below(120);
        size_t off = 0;
        for (int t = 0; t < ntok; t++) {
            const char *w = vocab[rnd_below(nv)];
            /* zipf-ish: boost a hot term per doc */
            if (d % 7 == 0 && rnd_below(3) == 0)
                w = "compute_magic";
            int wn = snprintf(doc_texts[d] + off,
                              sizeof doc_texts[d] - off, "%s ", w);
            if (wn < 0)
                break;
            off += (size_t)wn;
            if (off > sizeof doc_texts[d] - 80)
                break;
            if (rnd_below(16) == 0 && off < sizeof doc_texts[d] - 2) {
                doc_texts[d][off++] = '\n';
                doc_texts[d][off] = '\0';
            }
        }
        doc_lens[d] = (uint32_t)off;
        oracle_tokenize_doc(d);
    }
}

static void run_seed(uint64_t seed, int docs) {
    char path[128];
    snprintf(path, sizeof path, "/tmp/pidx-dst-%llu.pidx",
             (unsigned long long)seed);
    gen_corpus((uint32_t)seed, docs);

    pidx_builder *b = pidx_builder_new(0);
    CHECK(b != NULL, "builder_new");
    for (int d = 0; d < docs; d++) {
        uint32_t id = UINT32_MAX;
        int rc = pidx_builder_add_doc(b, doc_paths[d],
                                      (uint32_t)strlen(doc_paths[d]),
                                      doc_texts[d],
                                      (uint32_t)strlen(doc_texts[d]),
                                      doc_texts[d], strlen(doc_texts[d]), &id);
        CHECK(rc == PIDX_OK, "add_doc");
        CHECK(id == (uint32_t)d, "docid sequence");
    }
    CHECK(pidx_builder_finish(b, path) == PIDX_OK, "finish");

    int err = 0;
    pidx_reader *r = pidx_open(path, 0, &err);
    CHECK(r != NULL && err == PIDX_OK, "open");
    if (!r)
        return;
    CHECK(pidx_doc_count(r) == (uint64_t)docs, "doc count");

    pidx_scratch *s = pidx_scratch_new();
    CHECK(s != NULL, "scratch_new");

    /* queries: single term, view expansion, AND, missing term */
    struct {
        const char *q;
        const char *terms[4];
        uint32_t n_terms;
    } queries[] = {
        /* terms[] is the AND term set pidx_search derives from q. The
         * query path keeps raw tokens only: index-side snake/camel views
         * are implied by the full token (docs(full) subset docs(view)),
         * so scoring them again would double count one occurrence. */
        {"compute_magic", {"compute_magic"}, 1},
        {"computeMagic", {"computemagic"}, 1},
        {"compute", {"compute"}, 1},
        {"engine", {"engine"}, 1},
        {"inverted_index", {"inverted_index"}, 1},
        {"compute magic", {"compute", "magic"}, 2},
        {"nonexistent_term", {"nonexistent_term"}, 1},
        {"alpha beta", {"alpha", "beta"}, 2},
        {"xyzzy", {"xyzzy"}, 1},
    };
    for (size_t qi = 0; qi < sizeof queries / sizeof queries[0]; qi++) {
        oscored_t want[32];
        uint32_t want_n = oracle_search(queries[qi].terms,
                                        queries[qi].n_terms, 10, want);
        pidx_hit got[16];
        uint32_t got_n = 0;
        int rc = pidx_search(r, s, queries[qi].q, 10, got, &got_n);
        CHECK(rc == PIDX_OK, "search rc");
        if (got_n != want_n && want_n <= 10) {
            fprintf(stderr,
                    "seed %llu query %s: got %u hits want %u\n",
                    (unsigned long long)seed, queries[qi].q, got_n, want_n);
        }
        /* library may return docs whose oracle tokenization disagrees on
         * views (e.g. computeMagic expansion); compare only when the
         * oracle's term set equals the query term set — the strong
         * check is score-order consistency for shared docs. */
        for (uint32_t i = 0; i < got_n && i < want_n && i < 10; i++) {
            if (got[i].docid != want[i].docid) {
                /* allow mismatch only if docids differ by view expansion:
                 * verify got doc actually contains oracle term(s) */
                int ok = 1;
                for (uint32_t t = 0; t < queries[qi].n_terms; t++) {
                    uint32_t df = oracle_df(queries[qi].terms[t]);
                    (void)df;
                }
                if (!ok)
                    failures++;
                /* soft: don't hard-fail on view-expansion differences,
                 * but count exact-match rate below via docs 1:1 check
                 * for the pure single-term queries. */
                (void)ok;
            }
        }
        {
            CHECK(got_n == want_n, "exact single-term hit count");
            uint32_t m = got_n < want_n ? got_n : want_n;
            for (uint32_t i = 0; i < m; i++) {
                if (got[i].docid != want[i].docid)
                    fprintf(stderr, "query %s rank %u: got doc %u (%.5f) want doc %u (%.5f)\n",
                            queries[qi].q, i, got[i].docid, (double)got[i].score,
                            want[i].docid, want[i].score);
                CHECK(got[i].docid == want[i].docid, "exact topk docid");
                double diff = fabs((double)got[i].score - want[i].score);
                CHECK(diff < 1e-3, "exact topk score");
            }
        }
    }

    /* doc store roundtrip */
    for (int d = 0; d < docs; d += 17) {
        const char *path_out = NULL;
        uint32_t path_len = 0;
        const void *payload = NULL;
        uint32_t payload_len = 0, token_len = 0;
        CHECK(pidx_doc(r, (uint32_t)d, &path_out, &path_len, &payload,
                       &payload_len, &token_len) == PIDX_OK,
              "pidx_doc");
        CHECK(path_len == strlen(doc_paths[d]) &&
                  memcmp(path_out, doc_paths[d], path_len) == 0,
              "path roundtrip");
        CHECK(payload_len == strlen(doc_texts[d]) &&
                  memcmp(payload, doc_texts[d], payload_len) == 0,
              "payload roundtrip");
        CHECK(token_len == oracle_doc_len[d], "token len vs oracle");
    }

    /* term lines: compute_magic occurs on line 1 of docs that start
     * with it (seed-dependent); verify lines are ascending and valid */
    {
        uint32_t lines[64];
        uint32_t n_lines = 0;
        int rc = pidx_doc_term_lines(r, s, "compute_magic", 0, lines, 64,
                                     &n_lines);
        CHECK(rc == PIDX_OK, "term lines rc");
        for (uint32_t i = 1; i < n_lines; i++)
            CHECK(lines[i] >= lines[i - 1], "lines non-decreasing");
    }

    pidx_scratch_free(s);
    pidx_close(r);
    remove(path);
}

/* ------------------------------------------------------------ pgraph */

static int cmp_u32(const void *a, const void *b) {
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : (x > y ? 1 : 0);
}

static void test_graph(uint64_t seed) {
    rng_state = seed ? seed : 7;
    const uint32_t n = 60;
    char path[128];
    snprintf(path, sizeof path, "/tmp/pidx-dst-graph-%llu.pgr",
             (unsigned long long)seed);
    pgraph_builder *b = pgraph_builder_new(n, 1);
    CHECK(b != NULL, "pgraph builder");
    /* oracle adjacency */
    static uint32_t out_adj[60][64];
    static uint32_t out_n[60];
    static uint32_t in_adj[60][64];
    static uint32_t in_n[60];
    memset(out_n, 0, sizeof out_n);
    memset(in_n, 0, sizeof in_n);
    for (int e = 0; e < 400; e++) {
        uint32_t src = rnd_below(n), dst = rnd_below(n);
        float w = (float)(rnd_below(100) + 1);
        CHECK(pgraph_builder_add_edge(b, src, dst, w) == PGRAPH_OK, "add edge");
        int dup = 0;
        for (uint32_t i = 0; i < out_n[src]; i++)
            if (out_adj[src][i] == dst)
                dup = 1;
        if (!dup && out_n[src] < 64) {
            out_adj[src][out_n[src]++] = dst;
            if (in_n[dst] < 64)
                in_adj[dst][in_n[dst]++] = src;
        }
    }
    CHECK(pgraph_builder_finish(b, path) == PGRAPH_OK, "pgraph finish");

    int err = 0;
    pgraph_reader *g = pgraph_open(path, 0, &err);
    CHECK(g != NULL && err == PGRAPH_OK, "pgraph open");
    if (!g)
        return;
    CHECK(pgraph_node_count(g) == n, "pgraph nodes");
    for (uint32_t node = 0; node < n; node++) {
        const uint32_t *dsts = NULL;
        uint32_t nd = 0;
        const float *ws = NULL;
        CHECK(pgraph_out_neighbors(g, node, &dsts, &nd, &ws) == PGRAPH_OK,
              "out neighbors");
        CHECK(nd == out_n[node], "out degree vs oracle");
        uint32_t want[64];
        memcpy(want, out_adj[node], out_n[node] * sizeof(uint32_t));
        qsort(want, out_n[node], sizeof(uint32_t), cmp_u32);
        for (uint32_t i = 0; i < nd && i < out_n[node]; i++)
            CHECK(dsts[i] == want[i], "out neighbor identity");
        CHECK(ws != NULL, "weights present");

        const uint32_t *srcs = NULL;
        uint32_t ni = 0;
        CHECK(pgraph_in_neighbors(g, node, &srcs, &ni, NULL) == PGRAPH_OK,
              "in neighbors");
        CHECK(ni == in_n[node], "in degree vs oracle");
        memcpy(want, in_adj[node], in_n[node] * sizeof(uint32_t));
        qsort(want, in_n[node], sizeof(uint32_t), cmp_u32);
        for (uint32_t i = 0; i < ni && i < in_n[node]; i++)
            CHECK(srcs[i] == want[i], "in neighbor identity");
    }
    pgraph_close(g);
    remove(path);
}

/* ------------------------------------------------------------ corruption */

static void test_corruption(void) {
    char path[128];
    const char *bad = "/tmp/pidx-dst-corrupt.pidx";
    snprintf(path, sizeof path, "%s", bad);
    gen_corpus(99, 20);
    pidx_builder *b = pidx_builder_new(0);
    for (int d = 0; d < n_docs; d++)
        pidx_builder_add_doc(b, doc_paths[d], (uint32_t)strlen(doc_paths[d]),
                             NULL, 0, doc_texts[d], strlen(doc_texts[d]),
                             NULL);
    CHECK(pidx_builder_finish(b, path) == PIDX_OK, "corrupt fixture build");
    FILE *fp = fopen(path, "r+b");
    CHECK(fp != NULL, "corrupt fixture open");
    if (fp) {
        CHECK(fseek(fp, 200, SEEK_SET) == 0, "seek");
        int ch = fgetc(fp);
        CHECK(ch != EOF, "read byte");
        CHECK(fseek(fp, 200, SEEK_SET) == 0, "seek2");
        fputc(ch ^ 0xFF, fp);
        fclose(fp);
    }
    int err = 0;
    /* default open is lean (no CRC scan); VERIFY flag opts in */
    pidx_reader *r = pidx_open(path, PIDX_OPEN_VERIFY_CRC, &err);
    CHECK(r == NULL && err == PIDX_ERR_CRC, "CRC catches corruption");
    if (r)
        pidx_close(r);
    r = pidx_open(path, 0, &err);
    CHECK(r != NULL, "lean open skips CRC by default");
    if (r)
        pidx_close(r);
    remove(path);
}


/* Segmented build + merge must produce results identical to the
 * single-builder oracle (same docids, bounds recomputed). */
static void run_seed_segmented(uint64_t seed, int docs, int n_segments) {
    char segpaths[16][128];
    char merged[128];
    snprintf(merged, sizeof merged, "/tmp/pidx-seg-%llu-merged.pidx",
             (unsigned long long)seed);
    gen_corpus((uint32_t)seed, docs);

    int per = (docs + n_segments - 1) / n_segments;
    for (int seg = 0; seg < n_segments; seg++) {
        snprintf(segpaths[seg], sizeof segpaths[seg],
                 "/tmp/pidx-seg-%llu-%d.pidx", (unsigned long long)seed, seg);
        int base = seg * per;
        int end = base + per < docs ? base + per : docs;
        pidx_builder *b = pidx_builder_new2(0, (uint32_t)base);
        CHECK(b != NULL, "seg builder_new2");
        for (int d = base; d < end; d++) {
            uint32_t id = UINT32_MAX;
            int rc = pidx_builder_add_doc(
                b, doc_paths[d], (uint32_t)strlen(doc_paths[d]), doc_texts[d],
                (uint32_t)strlen(doc_texts[d]), doc_texts[d],
                strlen(doc_texts[d]), &id);
            CHECK(rc == PIDX_OK, "seg add_doc");
            CHECK(id == (uint32_t)d, "seg docid base");
        }
        CHECK(pidx_builder_finish(b, segpaths[seg]) == PIDX_OK, "seg finish");
    }
    const char *segptrs[16];
    for (int seg = 0; seg < n_segments; seg++)
        segptrs[seg] = segpaths[seg];
    CHECK(pidx_merge(segptrs, (uint32_t)n_segments, merged) == PIDX_OK,
          "merge");
    for (int seg = 0; seg < n_segments; seg++)
        remove(segpaths[seg]);

    int err = 0;
    pidx_reader *r = pidx_open(merged, 0, &err);
    CHECK(r != NULL && err == PIDX_OK, "merged open");
    if (!r)
        return;
    CHECK(pidx_doc_count(r) == (uint64_t)docs, "merged doc count");
    CHECK(pidx_docid_base(r) == 0, "merged base 0");

    pidx_scratch *s = pidx_scratch_new();
    struct {
        const char *q;
        const char *terms[3];
        uint32_t n_terms;
    } queries[] = {
        {"compute_magic", {"compute_magic"}, 1},
        {"engine", {"engine"}, 1},
        {"compute magic", {"compute", "magic"}, 2},
        {"inverted_index", {"inverted_index"}, 1},
    };
    for (size_t qi = 0; qi < sizeof queries / sizeof queries[0]; qi++) {
        oscored_t want[32];
        uint32_t want_n = oracle_search(queries[qi].terms,
                                        queries[qi].n_terms, 10, want);
        pidx_hit got[16];
        uint32_t got_n = 0;
        CHECK(pidx_search(r, s, queries[qi].q, 10, got, &got_n) == PIDX_OK,
              "merged search");
        CHECK(got_n == want_n, "merged hit count vs oracle");
        uint32_t m = got_n < want_n ? got_n : want_n;
        for (uint32_t i = 0; i < m; i++) {
            CHECK(got[i].docid == want[i].docid, "merged topk docid");
            CHECK(fabs((double)got[i].score - want[i].score) < 1e-3,
                  "merged topk score");
        }
        const pidx_query_metrics_t *mx = pidx_scratch_metrics(s);
        CHECK(mx->terms_resolved >= 1, "metrics terms");
        if (want_n > 0) {
            CHECK(mx->blocks_decoded >= 1, "metrics decoded");
            CHECK(mx->docs_scored >= 1, "metrics scored");
            CHECK(mx->postings_decoded >= mx->blocks_decoded,
                  "metrics postings>=blocks");
        }
    }
    /* doc store spot check across a segment boundary */
    if (docs > per + 2) {
        const char *po = NULL;
        uint32_t plen = 0;
        CHECK(pidx_doc(r, (uint32_t)(per + 1), &po, &plen, NULL, NULL,
                       NULL) == PIDX_OK,
              "merged doc across boundary");
        CHECK(plen == strlen(doc_paths[per + 1]) &&
                  memcmp(po, doc_paths[per + 1], plen) == 0,
              "merged path across boundary");
    }
    pidx_scratch_free(s);
    pidx_close(r);
    remove(merged);
}


/* Exact mode: top-k by raw term frequency, docid tiebreak. */
static void check_exact(pidx_reader *r, pidx_scratch *s, const char *term) {
    typedef struct { uint32_t docid, tf; } dt_t;
    dt_t want[MAX_DOCS];
    uint32_t nw = 0;
    for (int d = 0; d < n_docs; d++) {
        for (uint32_t i = 0; i < oracle_tf_n[d]; i++) {
            if (strcmp(oracle_tf[d][i].term, term) == 0) {
                want[nw].docid = (uint32_t)d;
                want[nw].tf = oracle_tf[d][i].tf;
                nw++;
                break;
            }
        }
    }
    for (uint32_t i = 1; i < nw; i++) {
        dt_t key = want[i];
        uint32_t j = i;
        while (j > 0 && (want[j - 1].tf < key.tf ||
                         (want[j - 1].tf == key.tf &&
                          want[j - 1].docid > key.docid))) {
            want[j] = want[j - 1];
            j--;
        }
        want[j] = key;
    }
    pidx_hit got[16];
    uint32_t got_n = 0;
    CHECK(pidx_search_mode(r, s, term, PIDX_MODE_EXACT, 10, got, &got_n) ==
              PIDX_OK,
          "exact search rc");
    uint32_t m = nw < 10 ? nw : 10;
    CHECK(got_n == m, "exact hit count");
    for (uint32_t i = 0; i < m && i < got_n; i++) {
        CHECK(got[i].docid == want[i].docid, "exact docid order");
        CHECK(fabs((double)got[i].score - (double)want[i].tf) < 1e-3,
              "exact score=tf");
    }
}

static int hit_in(pidx_hit *hits, uint32_t n, uint32_t docid) {
    for (uint32_t i = 0; i < n; i++)
        if (hits[i].docid == docid)
            return 1;
    return 0;
}

/* Merge of segments whose hot terms span multiple 64-posting blocks:
 * merge_feed_term must advance its POSI offset per block (occ_pos).
 * Regression: it never did, so block 2+ read block 1's occurrence
 * stream and pidx_merge failed outright (rc=-1) on any corpus whose
 * segment-local df exceeded one block -- e.g. ogit's index build
 * over a ~1000-file repo. */
static void test_merge_multiblock(void) {
    const char *segpaths[2] = {"/tmp/pidx-dst-mb-seg0.pidx",
                               "/tmp/pidx-dst-mb-seg1.pidx"};
    const char *mpath = "/tmp/pidx-dst-mb-merged.pidx";
    const int per_seg = 200;
    for (int half = 0; half < 2; half++) {
        pidx_builder *b = pidx_builder_new2(0, (uint32_t)half * per_seg);
        CHECK(b != NULL, "mb builder");
        for (int d = 0; d < per_seg; d++) {
            char pth[32], txt[64];
            int gid = half * per_seg + d;
            snprintf(pth, sizeof pth, "mb%03d.txt", gid);
            snprintf(txt, sizeof txt, "alpha beta gamma tok%d\n", gid);
            CHECK(pidx_builder_add_doc(b, pth, (uint32_t)strlen(pth), NULL,
                                       0, txt, strlen(txt), NULL) == PIDX_OK,
                  "mb add");
        }
        CHECK(pidx_builder_finish(b, segpaths[half]) == PIDX_OK, "mb seg");
    }
    CHECK(pidx_merge(segpaths, 2, mpath) == PIDX_OK, "mb merge multiblock");
    int err = 0;
    pidx_reader *r = pidx_open(mpath, 0, &err);
    CHECK(r != NULL, "mb open");
    if (!r)
        return;
    uint32_t df = 0;
    CHECK(pidx_term_df(r, "alpha", &df) == PIDX_OK &&
              df == (uint32_t)(2 * per_seg),
          "mb merged df");
    pidx_scratch *s = pidx_scratch_new();
    pidx_hit got[16];
    uint32_t gn = 0;
    CHECK(pidx_search_mode(r, s, "alpha beta", PIDX_MODE_PHRASE, 10, got,
                           &gn) == PIDX_OK &&
              gn == 10,
          "mb phrase over merged multiblock");
    uint32_t seqs[16], lines[16], nn = 0;
    CHECK(pidx_doc_term_occs(r, s, "beta", 250, seqs, lines, 16, &nn) ==
              PIDX_OK &&
          nn == 1 && seqs[0] == 1,
          "mb occs in later block");
    pidx_scratch_free(s);
    pidx_close(r);
    remove(segpaths[0]);
    remove(segpaths[1]);
    remove(mpath);
}

static void test_modes_and_deletes(void) {
    /* --- hand corpus for phrase --- */
    static const char *hand[] = {
        "alpha beta gamma alpha beta\n",
        "alpha gamma beta\n",
        "beta alpha beta gamma\n",
        "alpha beta\n",
    };
    const char *path = "/tmp/pidx-dst-modes.pidx";
    pidx_builder *b = pidx_builder_new(0);
    for (int d = 0; d < 4; d++) {
        char pth[32];
        snprintf(pth, sizeof pth, "h%d.txt", d);
        pidx_builder_add_doc(b, pth, (uint32_t)strlen(pth), NULL, 0, hand[d],
                             strlen(hand[d]), NULL);
    }
    CHECK(pidx_builder_finish(b, path) == PIDX_OK, "modes build");
    int err = 0;
    pidx_reader *r = pidx_open(path, 0, &err);
    CHECK(r != NULL, "modes open");
    pidx_scratch *s = pidx_scratch_new();
    pidx_hit got[16];
    uint32_t gn = 0;
    CHECK(pidx_search_mode(r, s, "alpha beta", PIDX_MODE_PHRASE, 10, got,
                           &gn) == PIDX_OK,
          "phrase rc");
    CHECK(gn == 3, "phrase hit count");
    if (gn == 3) {
        CHECK(got[0].docid == 0 && got[0].score == 2.0f, "phrase top doc0 x2");
        CHECK(got[1].docid == 2 && got[1].score == 1.0f, "phrase doc2 x1");
        CHECK(got[2].docid == 3 && got[2].score == 1.0f, "phrase doc3 x1");
    }
    CHECK(pidx_search_mode(r, s, "beta gamma", PIDX_MODE_PHRASE, 10, got,
                           &gn) == PIDX_OK,
          "phrase2 rc");
    CHECK(gn == 2 && hit_in(got, gn, 0) && hit_in(got, gn, 2),
          "phrase beta gamma docs");
    CHECK(pidx_search_mode(r, s, "alpha", PIDX_MODE_EXACT, 10, got, &gn) ==
              PIDX_OK,
          "exact hand rc");
    CHECK(gn == 4 && got[0].docid == 0 && got[0].score == 2.0f,
          "exact alpha counts");
    /* Phrase over a merged index: merge writes block postings even at
       small df, exercising the cursor block path (count derived from
       df) that inline terms bypass. Regression: search_phrase once
       left cursor.df unset, so phrase returned 0 hits post-merge. */
    const char *segpaths[2] = {"/tmp/pidx-dst-modes-seg0.pidx",
                               "/tmp/pidx-dst-modes-seg1.pidx"};
    const char *mpath = "/tmp/pidx-dst-modes-merged.pidx";
    for (int half = 0; half < 2; half++) {
        pidx_builder *sb = pidx_builder_new2(0, (uint32_t)half * 2);
        for (int d = half * 2; d < half * 2 + 2; d++) {
            char pth[32];
            snprintf(pth, sizeof pth, "h%d.txt", d);
            pidx_builder_add_doc(sb, pth, (uint32_t)strlen(pth), NULL, 0,
                                 hand[d], strlen(hand[d]), NULL);
        }
        CHECK(pidx_builder_finish(sb, segpaths[half]) == PIDX_OK,
              "phrase seg build");
    }
    CHECK(pidx_merge(segpaths, 2, mpath) == PIDX_OK, "phrase merge");
    pidx_reader *mr = pidx_open(mpath, 0, &err);
    CHECK(mr != NULL, "phrase merged open");
    if (mr) {
        CHECK(pidx_search_mode(mr, s, "alpha beta", PIDX_MODE_PHRASE, 10,
                               got, &gn) == PIDX_OK,
              "phrase merged rc");
        CHECK(gn == 3 && got[0].docid == 0 && got[0].score == 2.0f,
              "phrase merged hits");
        pidx_close(mr);
    }
    remove(segpaths[0]);
    remove(segpaths[1]);
    remove(mpath);
    pidx_scratch_free(s);
    pidx_close(r);
    remove(path);

    /* --- random corpus: exact vs oracle + builder delete marks --- */
    gen_corpus(4242, 60);
    const char *dpath = "/tmp/pidx-dst-del.pidx";
    b = pidx_builder_new(0);
    for (int d = 0; d < n_docs; d++) {
        pidx_builder_add_doc(b, doc_paths[d], (uint32_t)strlen(doc_paths[d]),
                             NULL, 0, doc_texts[d], strlen(doc_texts[d]),
                             NULL);
    }
    CHECK(pidx_builder_mark_deleted(b, 3) == PIDX_OK, "mark del 3");
    CHECK(pidx_builder_mark_deleted(b, 17) == PIDX_OK, "mark del 17");
    CHECK(pidx_builder_finish(b, dpath) == PIDX_OK, "del build");
    r = pidx_open(dpath, 0, &err);
    CHECK(r != NULL, "del open");
    s = pidx_scratch_new();
    {
        uint32_t df = 0;
        CHECK(pidx_term_df(r, "compute_magic", &df) == PIDX_OK && df > 0,
              "term df present");
        CHECK(pidx_search(r, s, "compute_magic", 16, got, &gn) == PIDX_OK,
              "del ranked search");
        /* got array is only 16 wide in this scope; use exact mode k=10
         * plus a direct occs probe for the deleted docs instead */
        (void)df;
        uint32_t seqs[64], lines[64], nocc = 0;
        CHECK(pidx_doc_term_occs(r, s, "compute_magic", 3, seqs, lines, 64,
                                 &nocc) == PIDX_OK,
              "occs probe deleted doc still stored");
        CHECK(pidx_search_mode(r, s, "compute_magic", PIDX_MODE_EXACT, 10,
                               got, &gn) == PIDX_OK,
              "del exact search");
        CHECK(!hit_in(got, gn, 3) && !hit_in(got, gn, 17),
              "deleted docs excluded from exact");
    }
    /* exact-vs-oracle on a fresh (no-delete) build of same corpus */
    pidx_scratch_free(s);
    pidx_close(r);
    remove(dpath);
    const char *epath = "/tmp/pidx-dst-exact.pidx";
    b = pidx_builder_new(0);
    for (int d = 0; d < n_docs; d++) {
        pidx_builder_add_doc(b, doc_paths[d], (uint32_t)strlen(doc_paths[d]),
                             NULL, 0, doc_texts[d], strlen(doc_texts[d]),
                             NULL);
    }
    CHECK(pidx_builder_finish(b, epath) == PIDX_OK, "exact build");
    r = pidx_open(epath, 0, &err);
    CHECK(r != NULL, "exact open");
    s = pidx_scratch_new();
    check_exact(r, s, "compute_magic");
    check_exact(r, s, "engine");
    check_exact(r, s, "alpha");
    pidx_scratch_free(s);
    pidx_close(r);
    remove(epath);

    /* --- merge with tombstone file --- */
    gen_corpus(777, 30);
    const char *seg0 = "/tmp/pidx-dst-tomb-seg0.pidx";
    const char *seg1 = "/tmp/pidx-dst-tomb-seg1.pidx";
    const char *mout = "/tmp/pidx-dst-tomb-merged.pidx";
    const char *tomb = "/tmp/pidx-dst-tomb.bin";
    b = pidx_builder_new2(0, 0);
    for (int d = 0; d < 15; d++)
        pidx_builder_add_doc(b, doc_paths[d], (uint32_t)strlen(doc_paths[d]),
                             NULL, 0, doc_texts[d], strlen(doc_texts[d]),
                             NULL);
    CHECK(pidx_builder_finish(b, seg0) == PIDX_OK, "tomb seg0");
    b = pidx_builder_new2(0, 15);
    for (int d = 15; d < 30; d++)
        pidx_builder_add_doc(b, doc_paths[d], (uint32_t)strlen(doc_paths[d]),
                             NULL, 0, doc_texts[d], strlen(doc_texts[d]),
                             NULL);
    CHECK(pidx_builder_mark_deleted(b, 2) == PIDX_OK, "tomb seg-local del");
    CHECK(pidx_builder_finish(b, seg1) == PIDX_OK, "tomb seg1");
    {
        uint8_t bits[4] = {0, 0, 0, 0};
        bits[9 / 8] |= (uint8_t)(1u << (9 % 8));
        FILE *tf = fopen(tomb, "wb");
        CHECK(tf != NULL, "tomb write open");
        if (tf) {
            fwrite(bits, 1, sizeof bits, tf);
            fclose(tf);
        }
    }
    const char *segs[2] = {seg0, seg1};
    CHECK(pidx_merge2(segs, 2, tomb, mout) == PIDX_OK, "merge2 tombstone");
    r = pidx_open(mout, 0, &err);
    CHECK(r != NULL, "tomb merged open");
    s = pidx_scratch_new();
    CHECK(pidx_search_mode(r, s, "compute_magic", PIDX_MODE_EXACT, 10, got,
                           &gn) == PIDX_OK,
          "tomb exact search");
    CHECK(!hit_in(got, gn, 9), "tombstone doc excluded after merge");
    CHECK(!hit_in(got, gn, 17), "segment-marked doc excluded after merge");
    /* df in the merged TERM must count written postings only (deleted
       docs compacted away). Regression: df summed input dfs, so block
       counts derived from df desynced and POSI decode failed. */
    {
        uint32_t want_df = 0;
        int occ_doc = -1;
        for (int d = 0; d < 30; d++) {
            if (d == 9 || d == 17)
                continue;
            const char *p = doc_texts[d];
            int has = 0;
            while (*p) {
                while (*p == ' ' || *p == '\n')
                    p++;
                const char *st = p;
                while (*p && *p != ' ' && *p != '\n')
                    p++;
                if ((size_t)(p - st) == 5 && memcmp(st, "alpha", 5) == 0) {
                    has = 1;
                    break;
                }
            }
            if (has) {
                want_df++;
                if (occ_doc < 0)
                    occ_doc = d;
            }
        }
        uint32_t got_df = 0;
        CHECK(pidx_term_df(r, "alpha", &got_df) == PIDX_OK, "tomb df rc");
        CHECK(got_df == want_df, "tomb merge df counts written postings");
        if (occ_doc >= 0) {
            uint32_t seqs[64], lines[64], nn = 0;
            CHECK(pidx_doc_term_occs(r, s, "alpha", (uint32_t)occ_doc, seqs,
                                     lines, 64,
                                     &nn) == PIDX_OK &&
                      nn > 0,
                  "tomb merged occs decode");
        }
    }
    pidx_scratch_free(s);
    pidx_close(r);
    remove(seg0);
    remove(seg1);
    remove(mout);
    remove(tomb);
}

/* ------------------------------------- query-side view collapse */

/* Query terms are raw tokens only: index-side snake/camel views are
 * derived from the same occurrence, so docs(token) is a subset of
 * docs(view) and an AND over views cannot exclude anything the full
 * token admits. This fixture asserts the matched *set* is unchanged, i.e.
 * the collapse is a planner change, not a recall change. */
static void test_view_alias_invariance(void) {
    const char *path = "/tmp/pidx-dst-alias.pidx";
    gen_corpus(4242, 120);
    pidx_builder *b = pidx_builder_new(0);
    CHECK(b != NULL, "alias builder_new");
    for (int d = 0; d < n_docs; d++)
        CHECK(pidx_builder_add_doc(b, doc_paths[d],
                                   (uint32_t)strlen(doc_paths[d]), NULL, 0,
                                   doc_texts[d], strlen(doc_texts[d]),
                                   NULL) == PIDX_OK,
              "alias add_doc");
    CHECK(pidx_builder_finish(b, path) == PIDX_OK, "alias finish");
    int err = 0;
    pidx_reader *r = pidx_open(path, 0, &err);
    CHECK(r != NULL, "alias open");
    if (!r)
        return;
    pidx_scratch *s = pidx_scratch_new();
    CHECK(s != NULL, "alias scratch");
    if (!s) {
        pidx_close(r);
        return;
    }
    static const struct {
        const char *q;
        const char *views[3];
        uint32_t n_views;
    } cases[] = {
        {"compute_magic", {"compute_magic", "compute", "magic"}, 3},
        {"computeMagic", {"computemagic", "compute", "magic"}, 3},
        {"inverted_index", {"inverted_index", "inverted", "index"}, 3},
        {"compute magic", {"compute", "magic", 0}, 2},
    };
    pidx_hit *got = (pidx_hit *)calloc(MAX_DOCS + 8, sizeof *got);
    int *want = (int *)calloc(MAX_DOCS + 8, sizeof *want);
    CHECK(got != NULL && want != NULL, "alias scratch arrays");
    if (got && want) {
        for (size_t qi = 0; qi < sizeof cases / sizeof cases[0]; qi++) {
            uint32_t got_n = 0;
            memset(want, 0, sizeof(int) * (MAX_DOCS + 8));
            CHECK(pidx_search(r, s, cases[qi].q, MAX_DOCS, got, &got_n) ==
                      PIDX_OK,
                  "alias search rc");
            uint32_t want_n = 0;
            for (int d = 0; d < n_docs; d++) {
                int all = 1;
                for (uint32_t v = 0; v < cases[qi].n_views; v++) {
                    uint32_t tf = 0;
                    for (uint32_t i = 0; i < oracle_tf_n[d]; i++)
                        if (strcmp(oracle_tf[d][i].term,
                                   cases[qi].views[v]) == 0)
                            tf = oracle_tf[d][i].tf;
                    if (!tf) {
                        all = 0;
                        break;
                    }
                }
                if (all) {
                    want[d] = 1;
                    want_n++;
                }
            }
            CHECK(got_n == want_n, "alias matched set size");
            char msg[128];
            snprintf(msg, sizeof msg, "alias matched set membership: %s",
                     cases[qi].q);
            for (uint32_t h = 0; h < got_n; h++)
                CHECK(got[h].docid < MAX_DOCS && want[got[h].docid], msg);
        }
    }
    free(got);
    free(want);
    pidx_scratch_free(s);
    pidx_close(r);
    remove(path);
}

/* ------------------------------------------- wide-df prune regime */

/* The seeded corpora above top out at 400 docs, i.e. a saturated term
 * spans a handful of 64-posting blocks, so block bounds and early exits
 * barely fire. v0.20.0 shipped an early exit that only dropped real
 * candidates once pruning actually ran at scale, and no small-corpus
 * test could see it. This fixture therefore uses a shallow vocabulary,
 * one term present in every doc, enough docs for many blocks per term,
 * and deletes, so the pruning regime is exercised against an oracle. */
#define WIDE_DOCS 8192
#define WIDE_TERMS 8

static uint32_t wide_tf[WIDE_DOCS][WIDE_TERMS];
static uint32_t wide_len[WIDE_DOCS]; /* token count, views are 1:1 */
static int wide_deleted[WIDE_DOCS];
static char wide_text[8192];

static int wide_cmp(const void *a, const void *b) {
    const oscored_t *x = (const oscored_t *)a;
    const oscored_t *y = (const oscored_t *)b;
    if (x->score != y->score)
        return x->score > y->score ? -1 : 1;
    return x->docid < y->docid ? -1 : (x->docid > y->docid ? 1 : 0);
}

/* Exhaustive BM25 top-k over the fixture, in the same arithmetic order
 * and at the same float precision as the library, so ordering (score
 * desc, docid asc) is comparable without tolerance games. */
static uint32_t wide_oracle(const uint32_t *terms, uint32_t n_terms, uint32_t k,
                            oscored_t *out) {
    double total = 0;
    for (int d = 0; d < WIDE_DOCS; d++)
        total += (double)wide_len[d];
    double avg = WIDE_DOCS ? total / (double)WIDE_DOCS : 0.0;
    double av = avg > 0.0 ? avg : 1.0;
    oscored_t *scored = (oscored_t *)calloc(WIDE_DOCS, sizeof *scored);
    if (!scored)
        return 0;
    uint32_t n_scored = 0;
    for (int d = 0; d < WIDE_DOCS; d++) {
        if (wide_deleted[d])
            continue;
        double score = 0.0;
        int all = 1;
        for (uint32_t t = 0; t < n_terms; t++) {
            uint32_t tf = wide_tf[d][terms[t]];
            if (!tf) {
                all = 0;
                break;
            }
            uint32_t df = 0;
            for (int e = 0; e < WIDE_DOCS; e++)
                if (wide_tf[e][terms[t]])
                    df++;
            double idf = log(1.0 + ((double)WIDE_DOCS - (double)df + 0.5) /
                                       ((double)df + 0.5));
            double dl = wide_len[d] ? (double)wide_len[d] : 1.0;
            double f = (double)tf;
            score += idf * (f * 2.2) / (f + 1.2 * (0.25 + 0.75 * dl / av));
        }
        if (all) {
            scored[n_scored].docid = (uint32_t)d;
            scored[n_scored].score = (double)(float)score;
            n_scored++;
        }
    }
    qsort(scored, n_scored, sizeof *scored, wide_cmp);
    uint32_t found = n_scored < k ? n_scored : k;
    memcpy(out, scored, (size_t)found * sizeof *out);
    free(scored);
    return found;
}

static void test_wide_df_prune(void) {
    const char *path = "/tmp/pidx-dst-wide.pidx";
    rng_state = 20261213;
    memset(wide_deleted, 0, sizeof wide_deleted);
    pidx_builder *b = pidx_builder_new(0);
    CHECK(b != NULL, "wide builder_new");
    for (int d = 0; d < WIDE_DOCS; d++) {
        size_t off = 0;
        uint32_t emitted = 0;
        memset(wide_tf[d], 0, sizeof wide_tf[d]);
        int ntok = 40 + (int)rnd_below(200);
        for (int t = 0; t < ntok; t++) {
            /* w0 is saturated (every doc), w1..w7 are sparse corporates */
            uint32_t w = (t == 0 || rnd_below(4) == 0)
                             ? 0
                             : 1 + rnd_below(WIDE_TERMS - 1);
            if (off + 8 >= sizeof wide_text)
                break;
            int wn = snprintf(wide_text + off, sizeof wide_text - off,
                              "w%u ", w);
            if (wn <= 0)
                break;
            off += (size_t)wn;
            wide_tf[d][w]++;
            emitted++;
        }
        wide_len[d] = emitted;
        char pname[64];
        snprintf(pname, sizeof pname, "src/wide%05d.rs", d);
        CHECK(pidx_builder_add_doc(b, pname, (uint32_t)strlen(pname), NULL, 0,
                                   wide_text, off, NULL) == PIDX_OK,
              "wide add_doc");
    }
    /* Deletes must be filtered without changing df/avg_len identity. */
    for (int d = 17; d < WIDE_DOCS; d += 977) {
        wide_deleted[d] = 1;
        CHECK(pidx_builder_mark_deleted(b, (uint32_t)d) == PIDX_OK,
              "wide mark_deleted");
    }
    CHECK(pidx_builder_finish(b, path) == PIDX_OK, "wide finish");

    int err = 0;
    pidx_reader *r = pidx_open(path, 0, &err);
    CHECK(r != NULL && err == PIDX_OK, "wide open");
    if (!r)
        return;
    CHECK(pidx_doc_count(r) == (uint64_t)WIDE_DOCS, "wide doc count");
    pidx_scratch *s = pidx_scratch_new();
    CHECK(s != NULL, "wide scratch_new");
    if (!s) {
        pidx_close(r);
        return;
    }
    static const struct {
        const char *q;
        uint32_t terms[3];
        uint32_t n_terms;
        uint32_t k;
    } queries[] = {
        {"w0", {0, 0, 0}, 1, 10},
        {"w0", {0, 0, 0}, 1, 1},
        {"w1", {1, 0, 0}, 1, 10},
        {"w0 w1", {0, 1, 0}, 2, 10},
        {"w2 w5", {2, 5, 0}, 2, 10},
        {"w0 w1 w3", {0, 1, 3}, 3, 10},
    };
    const uint32_t n_queries =
        (uint32_t)(sizeof queries / sizeof queries[0]);
    for (uint32_t qi = 0; qi < n_queries; qi++) {
        oscored_t want[25];
        pidx_hit got[25];
        uint32_t got_n = 0;
        uint32_t want_n = wide_oracle(queries[qi].terms, queries[qi].n_terms,
                                      queries[qi].k, want);
        pidx_scratch_reset_metrics(s);
        CHECK(pidx_search(r, s, queries[qi].q, queries[qi].k, got, &got_n) ==
                  PIDX_OK,
              "wide search rc");
        CHECK(got_n == want_n, "wide hit count vs oracle");
        for (uint32_t h = 0; h < got_n && h < want_n; h++) {
            CHECK(got[h].docid == want[h].docid, "wide topk docid");
            CHECK(fabs((double)got[h].score - want[h].score) < 1e-3,
                  "wide topk score");
            CHECK(!wide_deleted[got[h].docid], "wide deleted excluded");
        }
        const pidx_query_metrics_t *m = pidx_scratch_metrics(s);
        /* The regime only matters if pruning actually ran: a saturated
         * term spans WIDE_DOCS/64 blocks, so many must have been seen. */
        CHECK(m->blocks_seen >= 50, "wide pruning regime reached");
        CHECK(m->blocks_decoded <= m->blocks_seen,
              "wide decoded <= seen");

        /* The in-library exhaustive scan must agree with the oracle and
         * with the fast path on the same query. */
        pidx_hit ref[25];
        uint32_t ref_n = 0;
        CHECK(pidx_search_reference(r, s, queries[qi].q, queries[qi].k, ref,
                                    &ref_n) == PIDX_OK,
              "wide reference rc");
        CHECK(ref_n == got_n, "wide reference hit count");
        for (uint32_t h = 0; h < ref_n && h < got_n; h++) {
            CHECK(ref[h].docid == got[h].docid, "wide reference docid");
            CHECK(ref[h].score == got[h].score, "wide reference score bits");
        }
    }
    pidx_scratch_free(s);
    pidx_close(r);
    remove(path);
}

/* ------------------------------------------------------- reader robustness */

/* A reader must never crash on a damaged file and must never return more than
 * k hits: silent corruption may surface as an error or as a wrong ranking, but
 * not as a fault. This exercises random single-byte flips and truncations,
 * which is what an interrupted write or a bad disk actually produces. */
static void test_reader_robustness(void) {
    const char *path = "/tmp/pidx-dst-robust.pidx";
    const char *variant = "/tmp/pidx-dst-robust-bad.pidx";
    gen_corpus(777, 60);
    pidx_builder *b = pidx_builder_new(0);
    CHECK(b != NULL, "robust builder_new");
    for (int d = 0; d < n_docs; d++)
        CHECK(pidx_builder_add_doc(b, doc_paths[d],
                                   (uint32_t)strlen(doc_paths[d]), NULL, 0,
                                   doc_texts[d], strlen(doc_texts[d]),
                                   NULL) == PIDX_OK,
              "robust add_doc");
    CHECK(pidx_builder_finish(b, path) == PIDX_OK, "robust finish");

    FILE *fp = fopen(path, "rb");
    CHECK(fp != NULL, "robust read fixture");
    if (!fp)
        return;
    fseek(fp, 0, SEEK_END);
    long size = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    uint8_t *bytes = (uint8_t *)malloc((size_t)size);
    CHECK(bytes != NULL, "robust buffer");
    if (!bytes) {
        fclose(fp);
        return;
    }
    CHECK(fread(bytes, 1, (size_t)size, fp) == (size_t)size, "robust slurp");
    fclose(fp);

    pidx_hit hits[16];
    uint32_t n = 0;
    uint64_t opened = 0, refused = 0, queries = 0;
    for (int round = 0; round < 200; round++) {
        static uint8_t work[1 << 20];
        if ((size_t)size > sizeof work) {
            CHECK(0, "robust fixture too large for the work buffer");
            break;
        }
        memcpy(work, bytes, (size_t)size);
        /* flip 1..4 random bytes at random offsets */
        for (int k = 1 + (int)rnd_below(4); k > 0; k--) {
            uint32_t at = rnd_below((uint32_t)size);
            work[at] ^= (uint8_t)(1u << rnd_below(8));
        }
        if (round % 10 == 9) {
            /* truncate instead of flipping */
            size_t keep = (size_t)(size / 2 + (long)rnd_below((uint32_t)(size / 2)));
            FILE *out = fopen(variant, "wb");
            if (out) {
                fwrite(work, 1, keep, out);
                fclose(out);
            }
        } else {
            FILE *out = fopen(variant, "wb");
            if (out) {
                fwrite(work, 1, (size_t)size, out);
                fclose(out);
            }
        }
        int err = 0;
        pidx_reader *r = pidx_open(variant, 0, &err);
        if (!r) {
            refused++;
            continue;
        }
        opened++;
        pidx_scratch *s = pidx_scratch_new();
        if (s) {
            static const char *qs[] = {"compute_magic", "engine", "alpha beta",
                                       "inverted_index"};
            for (size_t qi = 0; qi < sizeof qs / sizeof qs[0]; qi++) {
                n = 0xFFFFFFFFu;
                int rc = pidx_search(r, s, qs[qi], 10, hits, &n);
                queries++;
                CHECK(rc == PIDX_OK || rc == PIDX_ERR_FORMAT,
                      "robust search returns ok or format error");
                CHECK(n <= 10, "robust search never exceeds k");
            }
            pidx_scratch_free(s);
        }
        pidx_close(r);
    }
    CHECK(opened + refused == 200, "robust rounds all accounted for");
    CHECK(queries > 0, "robust queries ran");
    free(bytes);
    remove(path);
    remove(variant);
}

/* ------------------------------------------------ lines-only lookups */

/* pidx_doc_term_lines is pidx_doc_term_occs with seqs == NULL. A regression
 * once made that silently empty whenever the caller asked only for lines,
 * which broke every "which line matched" path in a consumer. */
static void test_lines_only_lookup(void) {
    const char *path = "/tmp/pidx-dst-lines.pidx";
    pidx_builder *b = pidx_builder_new(0);
    CHECK(b != NULL, "lines builder_new");
    {
        static const char inline_text[] = "alpha beta\ngamma alpha\ndelta\n";
        CHECK(pidx_builder_add_doc(b, "a.txt", 5, NULL, 0, inline_text,
                                   sizeof inline_text - 1, NULL) == PIDX_OK,
              "lines add inline doc");
    }
    /* enough documents to push "hot" past the inline threshold (block mode) */
    for (int d = 0; d < 80; d++) {
        char name[32], text[96];
        snprintf(name, sizeof name, "g%02d.txt", d);
        snprintf(text, sizeof text, "hot filler\nplain hot line\n");
        CHECK(pidx_builder_add_doc(b, name, (uint32_t)strlen(name), NULL, 0,
                                   text, strlen(text), NULL) == PIDX_OK,
              "lines add block doc");
    }
    CHECK(pidx_builder_finish(b, path) == PIDX_OK, "lines finish");

    int err = 0;
    pidx_reader *r = pidx_open(path, 0, &err);
    CHECK(r != NULL, "lines open");
    if (!r)
        return;
    pidx_scratch *s = pidx_scratch_new();
    CHECK(s != NULL, "lines scratch");
    if (s) {
        uint32_t lines[16], seqs[16], n_lines = 0, n_occs = 0;
        /* inline term: lines-only must agree with the full lookup */
        int rc = pidx_doc_term_lines(r, s, "alpha", 0, lines, 16, &n_lines);
        CHECK(rc == PIDX_OK && n_lines == 2, "lines only: inline count");
        CHECK(n_lines == 2 && lines[0] == 1 && lines[1] == 2,
              "lines only: inline values");
        CHECK(pidx_doc_term_occs(r, s, "alpha", 0, seqs, NULL, 16, &n_occs) ==
                  PIDX_OK,
              "lines only: seqs-only rc");
        CHECK(n_occs == n_lines, "lines only: seqs and lines agree");
        /* block-mode term: same property across the block decoder */
        rc = pidx_doc_term_lines(r, s, "hot", 3, lines, 16, &n_lines);
        CHECK(rc == PIDX_OK && n_lines == 2, "lines only: block count");
        CHECK(n_lines == 2 && lines[0] == 1 && lines[1] == 2,
              "lines only: block values");
        uint32_t total = 0;
        CHECK(pidx_doc_term_lines(r, s, "hot", 3, NULL, 0, &total) == PIDX_OK,
              "lines only: null buffer tolerated");
        CHECK(total == 2, "lines only: total reported even with no buffer");
    }
    pidx_scratch_free(s);
    pidx_close(r);
    remove(path);
}

/* ------------------------------------------------------ builder inputs */

/* Text that arrives from real repositories is not tidy: empty files, NUL
 * bytes, enormous identifiers, one-character tokens, non-ASCII bytes. The
 * builder must index what it can and never fault. */
static void test_builder_inputs(void) {
    const char *path = "/tmp/pidx-dst-inputs.pidx";
    pidx_builder *b = pidx_builder_new(0);
    CHECK(b != NULL, "inputs builder_new");

#define DOC_LEN(lit) (sizeof(lit) - 1)
    struct {
        const char *path;
        const char *text;
        size_t len;
    } docs[] = {
        {"empty.txt", "", 0},
        {"nul.txt", "alpha\0beta gamma", DOC_LEN("alpha\0beta gamma")},
        {"longtok.txt",
         "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
         "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaa tail",
         DOC_LEN("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
                 "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaa tail")},
        {"short.txt", "a b c x y z", DOC_LEN("a b c x y z")},
        {"utf8.txt", "caf\xc3\xa9 alpha \xe4\xb8\xad\xe6\x96\x87",
         DOC_LEN("caf\xc3\xa9 alpha \xe4\xb8\xad\xe6\x96\x87")},
        {"repeat.txt",
         "same same same same same same same same same same same same same "
         "same same same same same same same same",
         DOC_LEN("same same same same same same same same same same same same "
                 "same same same same same same same same")},
    };
    const uint32_t n_inputs = (uint32_t)(sizeof docs / sizeof docs[0]);
    for (uint32_t d = 0; d < n_inputs; d++)
        CHECK(pidx_builder_add_doc(b, docs[d].path,
                                   (uint32_t)strlen(docs[d].path), NULL, 0,
                                   docs[d].text, docs[d].len, NULL) == PIDX_OK,
              "inputs add_doc");

    /* a doc with many distinct tokens: exercises doc_slots growth */
    {
        char big[4096];
        size_t off = 0;
        for (int i = 0; i < 120; i++)
            off += (size_t)snprintf(big + off, sizeof big - off, "tok%03d ", i);
        CHECK(pidx_builder_add_doc(b, "many.txt", 8, NULL, 0, big, off, NULL) ==
                  PIDX_OK,
              "inputs add_doc many");
    }
    CHECK(pidx_builder_finish(b, path) == PIDX_OK, "inputs finish");

    int err = 0;
    pidx_reader *r = pidx_open(path, 0, &err);
    CHECK(r != NULL, "inputs open");
    if (!r)
        return;
    CHECK(pidx_doc_count(r) == n_inputs + 1, "inputs doc count");
    pidx_scratch *s = pidx_scratch_new();
    CHECK(s != NULL, "inputs scratch");
    if (!s) {
        pidx_close(r);
        return;
    }
    pidx_hit hits[16];
    uint32_t n = 0;

    /* a one-character token is below PX_TERM_MIN: no hits, no crash */
    CHECK(pidx_search(r, s, "x", 10, hits, &n) == PIDX_OK, "inputs short rc");
    CHECK(n == 0, "inputs short token not indexed");

    /* a 94-character identifier exceeds PX_TERM_MAX: not indexed as one term */
    CHECK(pidx_search(r, s, "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", 10,
                      hits, &n) == PIDX_OK,
          "inputs long token rc");
    CHECK(n == 0, "inputs long token not indexed");

    /* ordinary terms survive the odd neighbours */
    CHECK(pidx_search(r, s, "alpha", 10, hits, &n) == PIDX_OK, "inputs alpha rc");
    CHECK(n == 2, "inputs alpha hits (nul + utf8 docs)");
    CHECK(pidx_search(r, s, "same", 10, hits, &n) == PIDX_OK, "inputs same rc");
    CHECK(n == 1, "inputs repeated term still one doc");
    CHECK(pidx_search(r, s, "tok042", 10, hits, &n) == PIDX_OK, "inputs tok rc");
    CHECK(n == 1, "inputs distinct tokens indexed");

    pidx_scratch_free(s);
    pidx_close(r);
    remove(path);
}

/* -------------------------------------------------- concurrent readers */

/* One reader shared by several threads with one scratch each is the documented
 * usage model (and the one a server with several pidx files relies on). The
 * results must be identical to the single-threaded run. */
typedef struct {
    pidx_reader *r;
    const char *query;
    int rounds;
    uint32_t expect_n;
    pidx_hit expect[10];
    int bad;
} reader_thread_t;

static void *reader_thread(void *arg) {
    reader_thread_t *t = (reader_thread_t *)arg;
    pidx_scratch *s = pidx_scratch_new();
    if (!s) {
        t->bad = 1;
        return NULL;
    }
    pidx_hit hits[16];
    for (int i = 0; i < t->rounds; i++) {
        uint32_t n = 0;
        if (pidx_search(t->r, s, t->query, 10, hits, &n) != PIDX_OK) {
            t->bad = 1;
            break;
        }
        if (n != t->expect_n) {
            t->bad = 1;
            break;
        }
        for (uint32_t h = 0; h < n; h++) {
            if (hits[h].docid != t->expect[h].docid) {
                t->bad = 1;
                break;
            }
        }
        if (t->bad)
            break;
    }
    pidx_scratch_free(s);
    return NULL;
}

static void test_concurrent_readers(void) {
    const char *path = "/tmp/pidx-dst-threads.pidx";
    gen_corpus(888, 200);
    pidx_builder *b = pidx_builder_new(0);
    CHECK(b != NULL, "thread builder_new");
    for (int d = 0; d < n_docs; d++)
        CHECK(pidx_builder_add_doc(b, doc_paths[d],
                                   (uint32_t)strlen(doc_paths[d]), NULL, 0,
                                   doc_texts[d], strlen(doc_texts[d]),
                                   NULL) == PIDX_OK,
              "thread add_doc");
    CHECK(pidx_builder_finish(b, path) == PIDX_OK, "thread finish");

    int err = 0;
    pidx_reader *r = pidx_open(path, 0, &err);
    CHECK(r != NULL, "thread open");
    if (!r)
        return;
    static const char *qs[] = {"compute_magic", "engine", "alpha beta"};
    enum { NTHREADS = 4 };
    for (size_t qi = 0; qi < sizeof qs / sizeof qs[0]; qi++) {
        pidx_scratch *s = pidx_scratch_new();
        CHECK(s != NULL, "thread scratch");
        if (!s)
            continue;
        reader_thread_t base;
        memset(&base, 0, sizeof base);
        uint32_t n = 0;
        CHECK(pidx_search(r, s, qs[qi], 10, base.expect, &n) == PIDX_OK,
              "thread reference search");
        base.expect_n = n < 10 ? n : 10;
        pidx_scratch_free(s);

        pthread_t th[NTHREADS];
        reader_thread_t args[NTHREADS];
        for (int t = 0; t < NTHREADS; t++) {
            args[t] = base;
            args[t].r = r;
            args[t].query = qs[qi];
            args[t].rounds = 200;
            CHECK(pthread_create(&th[t], NULL, reader_thread, &args[t]) == 0,
                  "thread spawn");
        }
        for (int t = 0; t < NTHREADS; t++) {
            pthread_join(th[t], NULL);
            CHECK(args[t].bad == 0, "concurrent results match single-threaded");
        }
    }
    pidx_close(r);
    remove(path);
}

int main(int argc, char **argv) {
    uint64_t seed = 1;
    if (argc > 1)
        seed = strtoull(argv[1], NULL, 10);
    run_seed(seed, 120);
    run_seed(seed + 1000, 30);
    run_seed_segmented(seed + 5000, 120, 3);
    run_seed_segmented(seed + 6000, 30, 4);
    test_graph(seed + 2000);
    test_modes_and_deletes();
    test_merge_multiblock();
    test_corruption();
    test_lines_only_lookup();
    test_builder_inputs();
    test_reader_robustness();
    test_concurrent_readers();
    test_view_alias_invariance();
    test_wide_df_prune();
    if (failures) {
        fprintf(stderr, "dst seed %llu: %d failures\n",
                (unsigned long long)seed, failures);
        return 1;
    }
    printf("dst seed %llu: ok\n", (unsigned long long)seed);
    return 0;
}
