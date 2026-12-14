/* pidx — segmented inverted index for code search.
 *
 * Zero-dependency C11 library in the fidx family tradition: one immutable
 * file per snapshot, section directory + trailing CRC32C, mmap reader with
 * zero hot-path allocation, block-max (BMW-style) top-k pruning over
 * BM25 scores. Pure C11 + POSIX mmap; no threads, no globals.
 */
#ifndef PIDX_H
#define PIDX_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    PIDX_OK = 0,
    PIDX_ERR_IO = -1,
    PIDX_ERR_FORMAT = -2,
    PIDX_ERR_CRC = -3,
    PIDX_ERR_NOMEM = -4,
    PIDX_ERR_ARG = -5,
    PIDX_ERR_TOO_LARGE = -6,
    PIDX_ERR_UNSUPPORTED = -7
};

/* Reader flags. Default open is lean: no whole-file CRC scan and no
 * term-directory walk (built lazily on first lookup). */
#define PIDX_OPEN_FAST 0x01u /* legacy no-op (open is always lean now) */
#define PIDX_OPEN_VERIFY_CRC 0x02u /* verify whole-file CRC32C at open */

/* Builder flags (tokenization views). */
#define PIDX_BUILD_NO_CAMEL 0x01u
#define PIDX_BUILD_NO_SNAKE 0x02u
#define PIDX_BUILD_NO_FULL 0x04u

typedef struct pidx_builder pidx_builder;
typedef struct pidx_reader pidx_reader;
typedef struct pidx_scratch pidx_scratch;

/* ------------------------------------------------------------------ */
/* Builder                                                             */
/* ------------------------------------------------------------------ */

pidx_builder *pidx_builder_new(uint32_t flags);
/* Segment builder: docids start at `docid_base`. Segments are merge
 * inputs for pidx_merge(), not standalone queryable snapshots (their
 * DOCS are segment-local while postings carry global docids). */
pidx_builder *pidx_builder_new2(uint32_t flags, uint32_t docid_base);
/* Merge segment files (built with docid_base ranges partitioning
 * [0,total_docs)) into one queryable snapshot at `out_path`.
 * Block score bounds are recomputed against the merged corpus
 * statistics. Segments may be built concurrently by the caller. */
int pidx_merge(const char *const *segment_paths, uint32_t n_segments,
               const char *out_path);
/* Merge with an additional global tombstone bitmap file (raw bytes,
 * bit i = docid i deleted; NULL = none). Tombstoned postings are
 * compacted away in the output. */
int pidx_merge2(const char *const *segment_paths, uint32_t n_segments,
                const char *tombstone_path, const char *out_path);
/* Tokenize `text` (NUL-terminated not required; `text_len` bytes),
 * index it as the next docid. `path` and `payload` are stored verbatim
 * in the doc store. Line numbers recorded for postings are the 1-based
 * line index within `text`. Returns PIDX_OK and stores the docid. */
int pidx_builder_add_doc(pidx_builder *b, const char *path, uint32_t path_len,
                         const void *payload, uint32_t payload_len,
                         const char *text, size_t text_len,
                         uint32_t *out_docid);
/* Write the immutable index file and free the builder. On error the
 * builder is still freed and a partial file may remain at `path`. */
int pidx_builder_finish(pidx_builder *b, const char *path);
void pidx_builder_free(pidx_builder *b);

/* ------------------------------------------------------------------ */
/* Reader                                                              */
/* ------------------------------------------------------------------ */

/* Open (mmap) an index file. On failure returns NULL and sets *err. */
pidx_reader *pidx_open(const char *path, uint32_t flags, int *err);
void pidx_close(pidx_reader *r);

uint64_t pidx_doc_count(const pidx_reader *r);
uint64_t pidx_docid_base(const pidx_reader *r);
uint64_t pidx_term_count(const pidx_reader *r);
double pidx_avg_doc_len(const pidx_reader *r);

/* Doc store lookup. Returned pointers borrow the mapping. */
int pidx_doc(const pidx_reader *r, uint32_t docid, const char **path,
             uint32_t *path_len, const void **payload,
             uint32_t *payload_len, uint32_t *token_len);

/* Per-query reusable scratch. One scratch per concurrent query thread;
 * a single reader may be shared across threads with distinct scratches. */
pidx_scratch *pidx_scratch_new(void);
void pidx_scratch_free(pidx_scratch *s);

typedef struct {
    uint32_t docid;
    float score;
} pidx_hit;

/* Per-query counters (auto-bench style required metadata): every
 * number is over one pidx_search call on this scratch. */
typedef struct {
    uint64_t terms_resolved;
    uint64_t blocks_seen;
    uint64_t blocks_skipped;  /* header-only skips, never decoded */
    uint64_t blocks_decoded;
    uint64_t postings_decoded;
    uint64_t docs_scored;
} pidx_query_metrics_t;

/* Metrics of the most recent search on this scratch (zeroed at new). */
const pidx_query_metrics_t *pidx_scratch_metrics(const pidx_scratch *s);
void pidx_scratch_reset_metrics(pidx_scratch *s);

/* Tokenize `query` with the same views as indexing, AND its terms, and
 * return up to `k` hits in scratch-owned `out` (caller provides storage
 * for k entries; k must be >= 1). Results sorted by score descending,
 * ties by docid ascending. `*n_out` receives the hit count. */
int pidx_search(pidx_reader *r, pidx_scratch *s, const char *query,
                uint32_t k, pidx_hit *out, uint32_t *n_out);

/* One posting block's identity and stored bound (diagnostics). */
typedef struct {
    uint32_t first_doc;
    uint32_t last_doc;
    float max_norm; /* max BM25 length-normalized tf in the block */
} pidx_block_info;

/* Report the posting-block directory of one term (ascending docid). Fills
 * up to `cap` blocks and sets *n_out to the total count; returns
 * PIDX_ERR_NOMEM when cap was too small, 1 when the term is absent. Harness/diagnostic use only. */
int pidx_term_blocks(pidx_reader *r, const char *term, pidx_block_info *out,
                     uint32_t cap, uint32_t *n_out);

/* Information-theoretic accounting for a built index (diagnostic).
 * Section byte counts are what the file spends; ideal bits are derived
 * from the data itself, so the gap is encoding overhead, not opinion. */
typedef struct {
    uint64_t terms;
    uint64_t postings;
    uint64_t occ_pairs;
    uint64_t docid_bits; /* sum term log2 C(N, df) */
    uint64_t tf_bits;    /* sum term df * H(tf | term) */
    uint64_t occ_bits;   /* sum posting log2 C(L, k) */
    uint64_t post_bytes;
    uint64_t posi_bytes;
    uint64_t lidx_bytes; /* per-doc line-start table */
    uint64_t term_bytes;
    uint64_t docs_bytes;
    uint64_t strn_bytes;
} pidx_cost_model_t;

/* Fill *out from the index at `path`. Reuses the reader's own decoders, so
 * the model cannot drift from the encoder. Diagnostic use only. */
int pidx_cost_model(const char *path, pidx_cost_model_t *out);

/* Diagnostic: POST byte breakdown into block headers, gap streams and tf
 * streams. Prices the next encoding decision. */
int pidx_post_breakdown(const char *path, uint64_t *hdr_bytes,
                        uint64_t *gap_bytes, uint64_t *tf_bytes,
                        uint64_t *blocks, uint64_t *max_tf_used);

/* Diagnostic: exception-coding headroom on the two POST entry streams, in
 * bits, measured from the shipped index with a byte model that mirrors
 * pack_for. `model_hits`/`model_misses` count blocks where the model
 * reproduces the bytes actually consumed, so a model that has drifted from
 * the encoder announces itself instead of producing a confident wrong answer. */
int pidx_for_headroom(const char *path, uint64_t *blocks,
                      uint64_t *cur_gap_bits, uint64_t *pfd_gap_bits,
                      uint64_t *cur_tf_bits, uint64_t *pfd_tf_bits,
                      uint64_t *model_hits, uint64_t *model_misses);

/* Diagnostic: histogram of chosen FOR bit widths (index 0..15) for gap and tf
 * streams, i.e. which decoder specialisations a corpus would actually hit. */
int pidx_for_widths(const char *path, uint32_t *gap_hist, uint32_t *tf_hist);

/* Diagnostic: modelled cost of an Elias-Fano style docid directory against the
 * gap streams the format ships today, both in bits, plus the per-block unary
 * pointers that random access would need. */
int pidx_ef_headroom(const char *path, uint64_t *cur_gap_bits,
                     uint64_t *ef_bits, uint64_t *ef_pointer_bits,
                     uint64_t *terms, uint64_t *block_count);

/* Exhaustive reference scan for the ranked path: same tokenizer, idf and
 * BM25 terms as pidx_search, but every posting is decoded, every doc that
 * matches all terms is scored, and no block skipping / theta early exit /
 * cursor seeking is applied. Ordering and per-doc scores are identical to
 * pidx_search while the fast path is sound; a disagreement is a pruning
 * or ranking defect. Harness/test oracle only -- cost is a full posting
 * scan plus two docid-wide accumulators. */
int pidx_search_reference(pidx_reader *r, pidx_scratch *s, const char *query,
                          uint32_t k, pidx_hit *out, uint32_t *n_out);

/* Query modes. RANKED is the BM25 view-expansion AND search above.
 * EXACT looks up the first query token's full lowercase form as one
 * dictionary term (no view expansion) and ranks by term frequency.
 * PHRASE matches consecutive raw tokens (by stored token sequence),
 * scored by occurrence count. Both skip delete-marked docs. */
enum {
    PIDX_MODE_RANKED = 0,
    PIDX_MODE_EXACT = 1,
    PIDX_MODE_PHRASE = 2
};
int pidx_search_mode(pidx_reader *r, pidx_scratch *s, const char *query,
                     int mode, uint32_t k, pidx_hit *out, uint32_t *n_out);

/* Occurrences of one term in one doc: token sequence numbers and line
 * numbers, ascending by sequence. (v1 files store lines only: seqs are
 * returned as 0 and phrase mode reports PIDX_ERR_UNSUPPORTED.) */
int pidx_doc_term_occs(pidx_reader *r, pidx_scratch *s, const char *term,
                       uint32_t docid, uint32_t *seqs, uint32_t *lines,
                       uint32_t cap, uint32_t *n_out);

/* Mark a local docid deleted in the builder. Postings are still
 * written; the DELE bitmap filters them at query time, and merge
 * compacts them away. */
int pidx_builder_mark_deleted(pidx_builder *b, uint32_t local_docid);

/* Collect the recorded line numbers of `term` (a single already-tokenized
 * term, e.g. "compute_magic") in `docid`. Lines are ascending. */
int pidx_doc_term_lines(pidx_reader *r, pidx_scratch *s, const char *term,
                        uint32_t docid, uint32_t *lines, uint32_t cap,
                        uint32_t *n_out);

/* Does the index contain `term` (single tokenized term)? */
int pidx_term_df(const pidx_reader *r, const char *term, uint32_t *out_df);

#ifdef __cplusplus
}
#endif
#endif /* PIDX_H */
