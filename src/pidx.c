#define _POSIX_C_SOURCE 200809L
#define _FILE_OFFSET_BITS 64
#include "pidx.h"
#include "common.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <pthread.h>
#include <stdatomic.h>

#define PX_MAGIC "PIDX"
#define PX_VERSION 4u /* final-state format; no legacy versions */
#define PX_TERM_BLOCK 32u
#define PX_POST_BLOCK 64u
#define PX_POST_HDR 28u /* max_tf, normf, n, entry_len, occ_len, first, last */
#define PX_TERM_MAX 64u
#define PX_TERM_MIN 2u
#define PX_MAX_POS 64u
#define PX_OCC_STORE_CAP 16u /* stored occ pairs per posting cap */
#define PX_DOC_ENTRY 20u
#define PX_MAX_QUERY_TERMS 64u

/* ------------------------------------------------------------------ */
/* helpers                                                             */
/* ------------------------------------------------------------------ */

static uint64_t px_hash(const char *s, size_t len) {
    /* Chunked FNV-style mix (build-time only; never persisted, so the
     * exact function is free to change). 8-byte steps via memcpy. */
    uint64_t h = 1469598103934665603ULL ^ (uint64_t)len;
    while (len >= 8) {
        uint64_t w;
        memcpy(&w, s, 8);
        h ^= w;
        h *= 1099511628211ULL;
        h ^= h >> 29;
        s += 8;
        len -= 8;
    }
    if (len) {
        uint64_t tail = 0;
        memcpy(&tail, s, len);
        h ^= tail;
        h *= 1099511628211ULL;
    }
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdULL;
    h ^= h >> 33;
    return h;
}

static char px_lower(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

static const uint8_t px_tokc[256] = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0,
    0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 1,
    0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
};

static int px_is_token_char(unsigned char c) {
    return px_tokc[c];
}

/* PForDelta bitpacking for one u32 stream:
 *   [u32 min][u8 width][packed LSB-first (v-min) truncated to width]
 *   [u32 n_exc][varint idx_delta][varint (v-min)] * n_exc
 * Width is chosen per stream by exact byte cost (packed bytes +
 * exception bytes over candidate widths from the value bit-length
 * histogram), so outlier values widen only themselves via the
 * exception list instead of widening the whole block (plain FOR
 * pays max-width for every value). Entropy-chosen: streams whose
 * values concentrate (line deltas, tf) stay near their entropy;
 * flat streams degrade to plain FOR with zero exceptions. */
static int pack_for(const uint32_t *vals, uint32_t n, px_buf_t *out) {
    uint32_t mn = n ? vals[0] : 0;
    uint32_t mx = mn;
    for (uint32_t i = 1; i < n; i++) {
        if (vals[i] < mn)
            mn = vals[i];
        if (vals[i] > mx)
            mx = vals[i];
    }
    uint32_t range = mx - mn;
    uint8_t max_w = range ? (uint8_t)(32 - __builtin_clz(range)) : 0;
    /* Width selection by bit-length histogram with suffix sums:
     * cost(w) = header + packed + exc-count field + exc*3 (avg
     * exception bytes). O(33) total after the histogram pass. */
    uint8_t best_w = max_w;
    {
        uint32_t hist[33] = {0};
        for (uint32_t i = 0; i < n; i++) {
            uint32_t d = vals[i] - mn;
            hist[d ? (uint8_t)(32 - __builtin_clz(d)) : 0]++;
        }
        uint32_t suffix[34] = {0};
        for (int bl = 32; bl >= 0; bl--)
            suffix[bl] = suffix[bl + 1] + hist[bl];
        uint64_t best_cost = UINT64_MAX;
        for (uint32_t w = 0; w <= max_w; w++) {
            uint32_t exc_w = suffix[w + 1];
            uint64_t cost = 5 + ((uint64_t)n * w + 7) / 8 + 4 +
                            (uint64_t)exc_w * 3;
            if (cost < best_cost) {
                best_cost = cost;
                best_w = (uint8_t)w;
            }
        }
    }
    uint8_t width = best_w;
    /* Reserve worst-case bytes once (packed + header + exceptions
     * at <=10B each), then write through a raw cursor. */
    {
        uint64_t worst = 5 + ((uint64_t)n * width + 7) / 8 + 4 +
                         (uint64_t)n * 10 + 8;
        if (worst > (uint64_t)(SIZE_MAX / 2))
            return -1;
        if (px_buf_reserve(out, out->len + (size_t)worst) != 0)
            return -1;
    }
    uint8_t *wp = out->data + out->len;
    uint8_t *const wp_start = wp;
    px_put_u32le(wp, mn);
    wp[4] = width;
    wp += 5;
    uint64_t acc = 0;
    int accbits = 0;
    uint64_t mask = width >= 64 ? UINT64_MAX : ((width == 0) ? 0 : ((1ULL << width) - 1ULL));
    uint32_t n_exc = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint64_t d = (uint64_t)(vals[i] - mn);
        if (d > mask)
            n_exc++;
        acc |= (d & mask) << accbits;
        accbits += width;
        while (accbits >= 8) {
            *wp++ = (uint8_t)(acc & 0xFFu);
            acc >>= 8;
            accbits -= 8;
        }
    }
    if (accbits > 0)
        *wp++ = (uint8_t)(acc & 0xFFu);
    px_put_u32le(wp, n_exc);
    wp += 4;
    if (n_exc) {
        uint64_t limit = width >= 32 ? UINT64_MAX : (1ULL << width);
        uint32_t prev_idx = 0;
        int have_prev = 0;
        for (uint32_t i = 0; i < n; i++) {
            uint64_t d = (uint64_t)(vals[i] - mn);
            if (d >= limit) {
                uint32_t idx_delta = have_prev ? (i - prev_idx - 1) : i;
                wp += px_varint_put(wp, idx_delta);
                wp += px_varint_put(wp, d);
                prev_idx = i;
                have_prev = 1;
            }
        }
    }
    out->len = (size_t)(wp - out->data);
    (void)wp_start;
    return 0;
}

static uint32_t for_packed_len(uint32_t n, uint8_t width) {
    return (uint32_t)(((uint64_t)n * width + 7u) / 8u);
}

/* Unpack n PFor values from p (bounded by end). Returns bytes consumed
 * (header + packed + exceptions) or 0 on error/bounds violation. */
static size_t unpack_for(const uint8_t *p, const uint8_t *end, uint32_t n,
                         uint32_t *out) {
    if (p + 5 > end)
        return 0;
    uint32_t mn = px_get_u32le(p);
    uint8_t width = p[4];
    const uint8_t *q = p + 5;
    if (width > 32 || (uint64_t)(end - q) < for_packed_len(n, width))
        return 0;
    if (width == 0) {
        for (uint32_t i = 0; i < n; i++)
            out[i] = mn;
    } else {
        uint64_t acc = 0;
        int accbits = 0;
        const uint8_t *cur = q;
        uint64_t mask = (1ULL << width) - 1ULL;
        for (uint32_t i = 0; i < n; i++) {
            while (accbits < width) {
                acc |= (uint64_t)(*cur++) << accbits;
                accbits += 8;
            }
            out[i] = mn + (uint32_t)(acc & mask);
            acc >>= width;
            accbits -= width;
        }
        q = cur;
    }
    if (q + 4 > end)
        return 0;
    uint32_t n_exc = px_get_u32le(q);
    q += 4;
    uint32_t idx = 0;
    int have_prev = 0;
    for (uint32_t e = 0; e < n_exc; e++) {
        uint64_t delta = 0, val = 0;
        size_t used = px_varint_get(q, end, &delta);
        if (!used)
            return 0;
        q += used;
        used = px_varint_get(q, end, &val);
        if (!used)
            return 0;
        q += used;
        idx = have_prev ? idx + 1 + (uint32_t)delta : (uint32_t)delta;
        if (idx >= n)
            return 0;
        out[idx] = mn + (uint32_t)val;
        have_prev = 1;
    }
    return (size_t)(q - p);
}

/* Skip one FOR stream without decoding values (bounds-checked):
 * header + packed bytes (from width) + exception list walk. */
static size_t unpack_for_skip(const uint8_t *p, const uint8_t *end,
                              uint32_t n) {
    if (p + 5 > end)
        return 0;
    uint8_t width = p[4];
    if (width > 32)
        return 0;
    const uint8_t *q = p + 5 + for_packed_len(n, width);
    if (q + 4 > end)
        return 0;
    uint32_t n_exc = px_get_u32le(q);
    q += 4;
    for (uint32_t e = 0; e < n_exc; e++) {
        uint64_t tmp = 0;
        size_t used = px_varint_get(q, end, &tmp);
        if (!used)
            return 0;
        q += used;
        used = px_varint_get(q, end, &tmp);
        if (!used)
            return 0;
        q += used;
    }
    return (size_t)(q - p);
}

/* -------------------------------------------------------------- builder */

typedef struct {
    uint32_t docid;
    uint32_t tf;
    uint32_t *seqs;
    uint32_t *lines;
    uint32_t n_lines;
} bposting_t;

typedef struct {
    char *term;
    uint32_t len;
    uint64_t hash;
    bposting_t *posts;
    uint32_t n_posts;
    uint32_t cap_posts;
} bterm_t;

typedef struct {
    uint32_t path_off, path_len, token_len, payload_off, payload_len;
} bdoc_t;

struct pidx_builder {
    uint32_t flags;
    uint32_t docid_base;
    px_buf_t strings;
    bdoc_t *docs;
    uint32_t n_docs, cap_docs;
    bterm_t *terms;
    uint32_t table_size;
    uint32_t n_terms;
    uint64_t total_tokens;
    uint8_t *deleted; /* bitmap over local docids, grown on demand */
    uint32_t deleted_cap_docs;
    uint32_t n_deleted;
    /* arena for posting occ arrays + reused per-doc tokenize buffers */
    struct arena_chunk {
        struct arena_chunk *next;
        size_t used, cap;
        uint8_t data[];
    } *arena_head;
    px_buf_t scratch_lower;
    void *scratch_toks; /* tok_t array, defined below */
    uint32_t scratch_toks_cap;
    /* per-doc term grouping (hash by term -> occ runs), reuses slots
     * across docs via generation stamps instead of sorting tokens */
    struct doc_slot {
        uint32_t gen;
        uint32_t entry_idx;
    } *doc_slots;
    uint32_t doc_slots_cap;
    uint32_t doc_gen;
    struct doc_term {
        const char *s;
        uint32_t len;
        uint32_t tf;
        uint32_t n_occ;
        uint32_t last_seq;
        uint32_t seqs[PX_OCC_STORE_CAP];
        uint32_t lines[PX_OCC_STORE_CAP];
    } *doc_terms;
    uint32_t doc_terms_cap;
    double *k_scratch; /* per-doc BM25 K table, built at finish */
    uint32_t k_cap;
};

static void *builder_arena_alloc(pidx_builder *b, size_t bytes) {
    bytes = (bytes + 7u) & ~(size_t)7u;
    struct arena_chunk *ch = b->arena_head;
    if (!ch || ch->used + bytes > ch->cap) {
        size_t cap = bytes > (1u << 20) ? bytes : (1u << 20);
        ch = (struct arena_chunk *)malloc(sizeof *ch + cap);
        if (!ch)
            return NULL;
        ch->next = b->arena_head;
        ch->used = 0;
        ch->cap = cap;
        b->arena_head = ch;
    }
    void *p = ch->data + ch->used;
    ch->used += bytes;
    return p;
}

static int bterm_push_posting(pidx_builder *b, bterm_t *t, uint32_t docid,
                              uint32_t tf,
                              const uint32_t *seqs, const uint32_t *lines,
                              uint32_t n_lines) {
    if (t->n_posts == t->cap_posts) {
        uint32_t cap = t->cap_posts ? t->cap_posts * 2 : 4;
        bposting_t *p = (bposting_t *)realloc(t->posts, cap * sizeof *p);
        if (!p)
            return PIDX_ERR_NOMEM;
        t->posts = p;
        t->cap_posts = cap;
    }
    bposting_t *post = &t->posts[t->n_posts++];
    post->docid = docid;
    post->tf = tf;
    post->n_lines = n_lines;
    post->lines = NULL;
    post->seqs = NULL;
    if (n_lines) {
        /* one arena block for both arrays (lines then seqs) */
        uint32_t *pool = (uint32_t *)builder_arena_alloc(
            b, (size_t)n_lines * 2 * sizeof(uint32_t));
        if (!pool)
            return PIDX_ERR_NOMEM;
        post->lines = pool;
        post->seqs = pool + n_lines;
        memcpy(post->lines, lines, n_lines * sizeof(uint32_t));
        memcpy(post->seqs, seqs, n_lines * sizeof(uint32_t));
    }
    return PIDX_OK;
}

static int builder_grow_table(pidx_builder *b) {
    uint32_t nsize = b->table_size ? b->table_size * 2 : 1024;
    bterm_t *nt = (bterm_t *)calloc(nsize, sizeof *nt);
    if (!nt)
        return PIDX_ERR_NOMEM;
    uint32_t mask = nsize - 1;
    for (uint32_t i = 0; i < b->table_size; i++) {
        bterm_t *t = &b->terms[i];
        if (!t->term)
            continue;
        uint32_t at = (uint32_t)(t->hash & mask);
        while (nt[at].term)
            at = (at + 1) & mask;
        nt[at] = *t;
    }
    free(b->terms);
    b->terms = nt;
    b->table_size = nsize;
    return PIDX_OK;
}

static bterm_t *builder_term(pidx_builder *b, const char *s, uint32_t len,
                             int create) {
    if (b->table_size == 0) {
        if (!create || builder_grow_table(b) != PIDX_OK)
            return NULL;
    }
    uint64_t h = px_hash(s, len);
    uint32_t mask = b->table_size - 1;
    uint32_t at = (uint32_t)(h & mask);
    while (b->terms[at].term) {
        bterm_t *t = &b->terms[at];
        if (t->hash == h && t->len == len && memcmp(t->term, s, len) == 0)
            return t;
        at = (at + 1) & mask;
    }
    if (!create)
        return NULL;
    if ((b->n_terms + 1) * 2 > b->table_size) {
        if (builder_grow_table(b) != PIDX_OK)
            return NULL;
        return builder_term(b, s, len, create);
    }
    char *dup = (char *)malloc((size_t)len + 1);
    if (!dup)
        return NULL;
    memcpy(dup, s, len);
    dup[len] = '\0';
    at = (uint32_t)(h & (b->table_size - 1));
    while (b->terms[at].term)
        at = (at + 1) & (b->table_size - 1);
    bterm_t *t = &b->terms[at];
    memset(t, 0, sizeof *t);
    t->term = dup;
    t->len = len;
    t->hash = h;
    b->n_terms++;
    return t;
}

/* Token occurrence. `s` is an offset into the doc lowercase buffer while
 * tokenizing (stored as a uintptr_t-packed offset), rebased to a real
 * pointer before sorting. */
typedef struct {
    const char *s;
    uint32_t len;
    uint32_t line;
    uint32_t seq;
} tok_t;

static int tok_push(tok_t **arr, uint32_t *n, uint32_t *cap, uint32_t off,
                    uint32_t len, uint32_t line, uint32_t seq) {
    if (len < PX_TERM_MIN || len > PX_TERM_MAX)
        return PIDX_OK;
    if (*n == *cap) {
        uint32_t ncap = *cap ? *cap * 2 : 256;
        tok_t *p = (tok_t *)realloc(*arr, ncap * sizeof *p);
        if (!p)
            return PIDX_ERR_NOMEM;
        *arr = p;
        *cap = ncap;
    }
    (*arr)[*n].s = (const char *)(uintptr_t)off;
    (*arr)[*n].len = len;
    (*arr)[*n].line = line;
    (*arr)[*n].seq = seq;
    (*n)++;
    return PIDX_OK;
}


static int emit_view(px_buf_t *lower, tok_t **arr, uint32_t *n, uint32_t *cap,
                     const char *s, size_t len, uint32_t line, uint32_t seq) {
    if (len > PX_TERM_MAX)
        len = PX_TERM_MAX; /* tok_push drops len>MAX; parts stay exact */
    size_t off = lower->len;
    char tmp[PX_TERM_MAX] = {0};
    for (size_t i = 0; i < len; i++)
        tmp[i] = px_lower(s[i]);
    if (px_buf_push(lower, tmp, len) != 0)
        return PIDX_ERR_NOMEM;
    return tok_push(arr, n, cap, (uint32_t)off, (uint32_t)len, line, seq);
}

/* Write segment starts of camelCase parts into starts[]; return count. */
static uint32_t camel_starts(const char *s, size_t len, size_t *starts) {
    uint32_t n = 1;
    starts[0] = 0;
    for (size_t i = 1; i < len; i++) {
        unsigned char prev = (unsigned char)s[i - 1];
        unsigned char cur = (unsigned char)s[i];
        int next_lower =
            (i + 1 < len && s[i + 1] >= 'a' && s[i + 1] <= 'z');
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

static int emit_token_views(pidx_builder *b, px_buf_t *lower, tok_t **arr,
                            uint32_t *n, uint32_t *cap, const char *raw,
                            size_t len, uint32_t line, uint32_t seq) {
    int rc;
    if (len <= PX_TERM_MAX) {
        /* Fast path: lowercase the raw token once; every view is a
         * slice of that copy (parts/segs share offsets). */
        size_t base_off = lower->len;
        char tmp[PX_TERM_MAX];
        for (size_t i = 0; i < len; i++)
            tmp[i] = px_lower(raw[i]);
        if (px_buf_push(lower, tmp, len) != 0)
            return PIDX_ERR_NOMEM;
        if (!(b->flags & PIDX_BUILD_NO_FULL)) {
            rc = tok_push(arr, n, cap, (uint32_t)base_off, (uint32_t)len,
                          line, seq);
            if (rc != PIDX_OK)
                return rc;
        }
        size_t i2 = 0;
        int first2 = 1;
        while (i2 <= len) {
            size_t j = i2;
            while (j < len && raw[j] != '_')
                j++;
            size_t plen = j - i2;
            int whole = first2 && j == len;
            if (plen > 0 && !(b->flags & PIDX_BUILD_NO_SNAKE)) {
                if (!whole || (b->flags & PIDX_BUILD_NO_FULL)) {
                    rc = tok_push(arr, n, cap, (uint32_t)(base_off + i2),
                                  (uint32_t)plen, line, seq);
                    if (rc != PIDX_OK)
                        return rc;
                }
            }
            if (!(b->flags & PIDX_BUILD_NO_CAMEL)) {
                size_t starts[PX_TERM_MAX + 1];
                uint32_t nseg = camel_starts(raw + i2, plen, starts);
                if (nseg > 1) {
                    for (uint32_t k = 0; k < nseg; k++) {
                        size_t seg_start = starts[k];
                        size_t seg_end = (k + 1 < nseg) ? starts[k + 1] : plen;
                        rc = tok_push(arr, n, cap,
                                      (uint32_t)(base_off + i2 + seg_start),
                                      (uint32_t)(seg_end - seg_start), line,
                                      seq);
                        if (rc != PIDX_OK)
                            return rc;
                    }
                }
            }
            first2 = 0;
            if (j >= len)
                break;
            i2 = j + 1;
        }
        return PIDX_OK;
    }
    if (!(b->flags & PIDX_BUILD_NO_FULL)) {
        rc = emit_view(lower, arr, n, cap, raw, len, line, seq);
        if (rc != PIDX_OK)
            return rc;
    }
    size_t i = 0;
    int first_part = 1;
    while (i <= len) {
        size_t j = i;
        while (j < len && raw[j] != '_')
            j++;
        size_t plen = j - i;
        int whole = first_part && j == len;
        if (plen > 0 && !(b->flags & PIDX_BUILD_NO_SNAKE)) {
            if (!whole || (b->flags & PIDX_BUILD_NO_FULL)) {
                rc = emit_view(lower, arr, n, cap, raw + i, plen, line, seq);
                if (rc != PIDX_OK)
                    return rc;
            }
        }
        if (!(b->flags & PIDX_BUILD_NO_CAMEL)) {
            size_t starts[PX_TERM_MAX + 1];
            uint32_t nseg = camel_starts(raw + i, plen, starts);
            if (nseg > 1) {
                for (uint32_t k = 0; k < nseg; k++) {
                    size_t seg_start = starts[k];
                    size_t seg_end = (k + 1 < nseg) ? starts[k + 1] : plen;
                    rc = emit_view(lower, arr, n, cap, raw + i + seg_start,
                                   seg_end - seg_start, line, seq);
                    if (rc != PIDX_OK)
                        return rc;
                }
            }
        }
        first_part = 0;
        if (j >= len)
            break;
        i = j + 1;
    }
    return PIDX_OK;
}

pidx_builder *pidx_builder_new2(uint32_t flags, uint32_t docid_base) {
    pidx_builder *b = (pidx_builder *)calloc(1, sizeof *b);
    if (!b)
        return NULL;
    b->flags = flags;
    b->docid_base = docid_base;
    if (builder_grow_table(b) != PIDX_OK) {
        free(b);
        return NULL;
    }
    return b;
}

pidx_builder *pidx_builder_new(uint32_t flags) {
    return pidx_builder_new2(flags, 0);
}

int pidx_builder_mark_deleted(pidx_builder *b, uint32_t local_docid) {
    if (!b)
        return PIDX_ERR_ARG;
    uint32_t need = local_docid + 1;
    if (need > b->deleted_cap_docs) {
        uint32_t ncap = b->deleted_cap_docs ? b->deleted_cap_docs : 1024;
        while (ncap < need)
            ncap *= 2;
        uint8_t *np = (uint8_t *)realloc(b->deleted, (size_t)(ncap + 7) / 8);
        if (!np)
            return PIDX_ERR_NOMEM;
        memset(np + (b->deleted_cap_docs + 7) / 8, 0,
               (size_t)((ncap + 7) / 8 - (b->deleted_cap_docs + 7) / 8));
        b->deleted = np;
        b->deleted_cap_docs = ncap;
    }
    uint8_t mask = (uint8_t)(1u << (local_docid % 8));
    uint8_t *byte = &b->deleted[local_docid / 8];
    if (!(*byte & mask)) {
        *byte = (uint8_t)(*byte | mask);
        b->n_deleted++;
    }
    return PIDX_OK;
}

static int doc_slots_grow(pidx_builder *b, uint32_t n_entries) {
    uint32_t ncap = b->doc_slots_cap ? b->doc_slots_cap * 2 : 8192;
    struct doc_slot *ns =
        (struct doc_slot *)calloc(ncap, sizeof *ns);
    if (!ns)
        return PIDX_ERR_NOMEM;
    b->doc_gen++;
    if (b->doc_gen == 0) {
        /* generation wrapped: ns is zeroed anyway; restart at 1 */
        b->doc_gen = 1;
    }
    uint32_t mask = ncap - 1;
    for (uint32_t i = 0; i < n_entries; i++) {
        struct doc_term *e = &b->doc_terms[i];
        uint32_t at = (uint32_t)(px_hash(e->s, e->len) & mask);
        while (ns[at].gen == b->doc_gen)
            at = (at + 1) & mask;
        ns[at].gen = b->doc_gen;
        ns[at].entry_idx = i;
    }
    free(b->doc_slots);
    b->doc_slots = ns;
    b->doc_slots_cap = ncap;
    return PIDX_OK;
}

int pidx_builder_add_doc(pidx_builder *b, const char *path, uint32_t path_len,
                         const void *payload, uint32_t payload_len,
                         const char *text, size_t text_len,
                         uint32_t *out_docid) {
    if (!b || !path || !text)
        return PIDX_ERR_ARG;
    uint32_t docid = b->docid_base + b->n_docs;
    uint32_t path_off = (uint32_t)b->strings.len;
    if (px_buf_push(&b->strings, path, path_len) != 0)
        return PIDX_ERR_NOMEM;
    uint32_t payload_off = (uint32_t)b->strings.len;
    if (payload && payload_len &&
        px_buf_push(&b->strings, payload, payload_len) != 0)
        return PIDX_ERR_NOMEM;
    if (b->n_docs == b->cap_docs) {
        uint32_t ncap = b->cap_docs ? b->cap_docs * 2 : 256;
        bdoc_t *p = (bdoc_t *)realloc(b->docs, ncap * sizeof *p);
        if (!p)
            return PIDX_ERR_NOMEM;
        b->docs = p;
        b->cap_docs = ncap;
    }

    px_buf_t *lowerp = &b->scratch_lower;
    lowerp->len = 0;
    tok_t *toks = (tok_t *)b->scratch_toks;
    uint32_t n_toks = 0, cap_toks = b->scratch_toks_cap;
    uint32_t line = 1;
    uint32_t seq = 0;
    size_t i = 0;
    int rc = PIDX_OK;
    while (i < text_len) {
        unsigned char c = (unsigned char)text[i];
        if (c == '\n') {
            line++;
            i++;
            continue;
        }
        if (!px_is_token_char(c)) {
            i++;
            continue;
        }
        size_t start = i;
        while (i < text_len && px_is_token_char((unsigned char)text[i]) &&
               text[i] != '\n')
            i++;
        rc = emit_token_views(b, lowerp, &toks, &n_toks, &cap_toks,
                              text + start, i - start, line, seq);
        seq++;
        if (rc != PIDX_OK)
            break;
    }
    for (uint32_t t = 0; rc == PIDX_OK && t < n_toks; t++)
        toks[t].s = (const char *)(lowerp->data + (uintptr_t)toks[t].s);

    uint32_t doc_tokens = 0;
    if (rc == PIDX_OK) {
        if (!b->doc_slots) {
            /* first doc: allocate the slot table (gen stamps start 0) */
            b->doc_slots_cap = 8192;
            b->doc_slots =
                (struct doc_slot *)calloc(b->doc_slots_cap, sizeof *b->doc_slots);
            if (!b->doc_slots)
                rc = PIDX_ERR_NOMEM;
        }
        uint32_t n_entries = 0;
        if (rc == PIDX_OK) {
            b->doc_gen++;
            if (b->doc_gen == 0) {
                memset(b->doc_slots, 0,
                       b->doc_slots_cap * sizeof *b->doc_slots);
                b->doc_gen = 1;
            }
            uint32_t mask = b->doc_slots_cap - 1;
            for (uint32_t t = 0; t < n_toks && rc == PIDX_OK; t++) {
                const char *ts = toks[t].s;
                uint32_t tlen = toks[t].len;
                uint32_t at = (uint32_t)(px_hash(ts, tlen) & mask);
                while (b->doc_slots[at].gen == b->doc_gen) {
                    struct doc_term *e =
                        &b->doc_terms[b->doc_slots[at].entry_idx];
                    if (e->len == tlen && memcmp(e->s, ts, tlen) == 0)
                        break;
                    at = (at + 1) & mask;
                }
                uint32_t eidx;
                if (b->doc_slots[at].gen != b->doc_gen) {
                    if (n_entries + 1 > b->doc_slots_cap * 3 / 4) {
                        rc = doc_slots_grow(b, n_entries);
                        if (rc != PIDX_OK)
                            break;
                        mask = b->doc_slots_cap - 1;
                        at = (uint32_t)(px_hash(ts, tlen) & mask);
                        while (b->doc_slots[at].gen == b->doc_gen)
                            at = (at + 1) & mask;
                    }
                    if (n_entries == b->doc_terms_cap) {
                        uint32_t ncap = b->doc_terms_cap
                                            ? b->doc_terms_cap * 2
                                            : 1024;
                        struct doc_term *np = (struct doc_term *)realloc(
                            b->doc_terms, (size_t)ncap * sizeof *np);
                        if (!np) {
                            rc = PIDX_ERR_NOMEM;
                            break;
                        }
                        b->doc_terms = np;
                        b->doc_terms_cap = ncap;
                    }
                    eidx = n_entries++;
                    struct doc_term *e = &b->doc_terms[eidx];
                    memset(e, 0, sizeof *e);
                    e->s = ts;
                    e->len = tlen;
                    e->last_seq = UINT32_MAX;
                    b->doc_slots[at].gen = b->doc_gen;
                    b->doc_slots[at].entry_idx = eidx;
                } else {
                    eidx = b->doc_slots[at].entry_idx;
                }
                struct doc_term *e = &b->doc_terms[eidx];
                if (toks[t].seq != e->last_seq) {
                    e->tf++;
                    if (e->n_occ < PX_OCC_STORE_CAP) {
                        e->seqs[e->n_occ] = toks[t].seq;
                        e->lines[e->n_occ] = toks[t].line;
                        e->n_occ++;
                    }
                    e->last_seq = toks[t].seq;
                }
            }
            for (uint32_t ei = 0; ei < n_entries && rc == PIDX_OK; ei++) {
                struct doc_term *e = &b->doc_terms[ei];
                bterm_t *term = builder_term(b, e->s, e->len, 1);
                if (!term) {
                    rc = PIDX_ERR_NOMEM;
                    break;
                }
                rc = bterm_push_posting(b, term, docid, e->tf, e->seqs,
                                        e->lines, e->n_occ);
                if (rc == PIDX_OK)
                    doc_tokens += e->tf;
            }
        }
    }
    b->scratch_toks = toks;
    b->scratch_toks_cap = cap_toks;
    /* lower buffer and toks array are builder-owned scratch, reused */
    if (rc != PIDX_OK)
        return rc;

    b->docs[b->n_docs].path_off = path_off;
    b->docs[b->n_docs].path_len = path_len;
    b->docs[b->n_docs].token_len = doc_tokens;
    b->docs[b->n_docs].payload_off = payload_off;
    b->docs[b->n_docs].payload_len = payload_len;
    b->n_docs++;
    b->total_tokens += doc_tokens;
    if (out_docid)
        *out_docid = docid;
    return PIDX_OK;
}

static int term_ptr_cmp(const void *a, const void *b) {
    const bterm_t *x = *(bterm_t * const *)a;
    const bterm_t *y = *(bterm_t * const *)b;
    return strcmp(x->term, y->term);
}

void pidx_builder_free(pidx_builder *b) {
    if (!b)
        return;
    if (b->terms) {
        for (uint32_t i = 0; i < b->table_size; i++) {
            if (b->terms[i].term) {
                /* occ arrays live in the arena (freed below) */
                free(b->terms[i].posts);
                free(b->terms[i].term);
            }
        }
    }
    {
        struct arena_chunk *ch = b->arena_head;
        while (ch) {
            struct arena_chunk *next = ch->next;
            free(ch);
            ch = next;
        }
    }
    px_buf_free(&b->scratch_lower);
    free(b->scratch_toks);
    free(b->k_scratch);
    free(b->doc_slots);
    free(b->doc_terms);
    free(b->terms);
    free(b->docs);
    free(b->deleted);
    px_buf_free(&b->strings);
    free(b);
}

int pidx_builder_finish(pidx_builder *b, const char *path) {
    if (!b || !path)
        return PIDX_ERR_ARG;
    int rc = PIDX_ERR_IO;
    px_writer_t w;
    int w_live = 0;
    bterm_t **sorted = NULL;
    uint64_t *post_off = NULL, *post_len = NULL;
    px_buf_t block = {0};
    px_buf_t occbuf = {0};
    px_buf_t impbuf = {0};

    uint32_t n_terms = 0;
    for (uint32_t i = 0; i < b->table_size; i++)
        if (b->terms[i].term)
            n_terms++;
    sorted = (bterm_t **)malloc((n_terms ? n_terms : 1) * sizeof *sorted);
    post_off = (uint64_t *)calloc(n_terms ? n_terms : 1, sizeof(uint64_t));
    post_len = (uint64_t *)calloc(n_terms ? n_terms : 1, sizeof(uint64_t));
    if (!sorted || !post_off || !post_len)
        goto done;
    {
        uint32_t si = 0;
        for (uint32_t i = 0; i < b->table_size; i++)
            if (b->terms[i].term)
                sorted[si++] = &b->terms[i];
    }
    if (n_terms > 1)
        qsort(sorted, n_terms, sizeof *sorted, term_ptr_cmp);
    if (px_writer_init(&w, path) != 0)
        goto done;
    w_live = 1;

    px_section_t secs[6];
    uint32_t n_secs = 0;

    if (px_writer_align8(&w) != 0)
        goto done;
    secs[n_secs].offset = px_writer_tell(&w);
    memcpy(secs[n_secs].fourcc, "STRN", 4);
    secs[n_secs].len = b->strings.len;
    if (px_writer_write(&w, b->strings.data, b->strings.len) != 0)
        goto done;
    n_secs++;

    if (px_writer_align8(&w) != 0)
        goto done;
    secs[n_secs].offset = px_writer_tell(&w);
    memcpy(secs[n_secs].fourcc, "DOCS", 4);
    secs[n_secs].len = (uint64_t)b->n_docs * PX_DOC_ENTRY;
    for (uint32_t d = 0; d < b->n_docs; d++) {
        uint8_t ent[PX_DOC_ENTRY];
        px_put_u32le(ent + 0, b->docs[d].path_off);
        px_put_u32le(ent + 4, b->docs[d].path_len);
        px_put_u32le(ent + 8, b->docs[d].token_len);
        px_put_u32le(ent + 12, b->docs[d].payload_off);
        px_put_u32le(ent + 16, b->docs[d].payload_len);
        if (px_writer_write(&w, ent, sizeof ent) != 0)
            goto done;
    }
    n_secs++;

    if (px_writer_align8(&w) != 0)
        goto done;
    secs[n_secs].offset = px_writer_tell(&w);
    memcpy(secs[n_secs].fourcc, "POST", 4);
    uint64_t post_start = px_writer_tell(&w);
    /* Per-doc BM25 K table: one division per doc here instead of
     * two per posting in the norm loops below. Values are bit-
     * identical to the per-posting computation (same expression). */
    if (b->n_docs > b->k_cap) {
        double *nk = (double *)realloc(b->k_scratch,
                                       b->n_docs * sizeof(double));
        if (!nk)
            goto done;
        b->k_scratch = nk;
        b->k_cap = b->n_docs;
    }
    {
        double avgl_all2 = b->n_docs
                               ? (double)b->total_tokens / (double)b->n_docs
                               : 1.0;
        for (uint32_t d = 0; d < b->n_docs; d++) {
            double dl = b->docs[d].token_len ? (double)b->docs[d].token_len : 1.0;
            b->k_scratch[d] = 1.2 * (0.25 + 0.75 * dl / avgl_all2);
        }
    }
    for (uint32_t t = 0; t < n_terms; t++) {
        bterm_t *term = sorted[t];
        post_off[t] = px_writer_tell(&w);
        uint32_t p = 0;
        while (p < term->n_posts) {
            uint32_t chunk = term->n_posts - p;
            if (chunk > PX_POST_BLOCK)
                chunk = PX_POST_BLOCK;
            block.len = 0;
            occbuf.len = 0;
            float block_max_norm = 0.0f;
            uint32_t block_max_tf = 0;
            /* Block-max bound computed in the single encoding pass
             * below using the per-doc K table built before this loop. */
            {
                /* v4 FOR-bitpacked streams (see pack_for). */
                uint32_t gaps[PX_POST_BLOCK];
                uint32_t tfs_arr[PX_POST_BLOCK];
                uint32_t noccs_arr[PX_POST_BLOCK];
                uint32_t seqd[PX_POST_BLOCK * PX_OCC_STORE_CAP];
                uint32_t lined[PX_POST_BLOCK * PX_OCC_STORE_CAP];
                uint32_t n_occ_total = 0;
                uint32_t prev_doc = term->posts[p].docid;
                for (uint32_t x = 0; x < chunk; x++) {
                    bposting_t *post = &term->posts[p + x];
                    if (x > 0)
                        gaps[x - 1] = post->docid - prev_doc;
                    prev_doc = post->docid;
                    {
                        double f = (double)post->tf;
                        double norm = (f * 2.2) /
                                      (f + b->k_scratch[post->docid -
                                                        b->docid_base]);
                        if ((float)norm > block_max_norm)
                            block_max_norm = (float)norm;
                        if (post->tf > block_max_tf)
                            block_max_tf = post->tf;
                    }
                    tfs_arr[x] = post->tf;
                    noccs_arr[x] = post->n_lines;
                    uint32_t prev_line = 0, prev_seq = 0;
                    for (uint32_t li = 0; li < post->n_lines; li++) {
                        seqd[n_occ_total] = post->seqs[li] - prev_seq;
                        prev_seq = post->seqs[li];
                        lined[n_occ_total] = post->lines[li] - prev_line;
                        prev_line = post->lines[li];
                        n_occ_total++;
                    }
                }
                if (pack_for(gaps, chunk - 1, &block) != 0 ||
                    pack_for(tfs_arr, chunk, &block) != 0 ||
                    pack_for(noccs_arr, chunk, &block) != 0 ||
                    pack_for(seqd, n_occ_total, &occbuf) != 0 ||
                    pack_for(lined, n_occ_total, &occbuf) != 0)
                    goto done;
            }
            uint8_t hdr[PX_POST_HDR];
            {
                uint32_t norm_bits;
                memcpy(&norm_bits, &block_max_norm, 4);
                px_put_u32le(hdr + 0, block_max_tf);
                px_put_u32le(hdr + 4, norm_bits);
            }
            px_put_u32le(hdr + 8, chunk);
            px_put_u32le(hdr + 12, (uint32_t)block.len);
            px_put_u32le(hdr + 16, (uint32_t)occbuf.len);
            px_put_u32le(hdr + 20, term->posts[p].docid);
            px_put_u32le(hdr + 24, term->posts[p + chunk - 1].docid);
            if (px_writer_write(&w, hdr, sizeof hdr) != 0 ||
                px_writer_write(&w, block.data, block.len) != 0 ||
                px_writer_write(&w, occbuf.data, occbuf.len) != 0)
                goto done;
            p += chunk;
        }
        post_len[t] = px_writer_tell(&w) - post_off[t];
        /* Impact head: top-64 postings by tf-norm (ties: docid asc),
         * buffered for the IMPC section written after POST. */
        {
            float inorm[64];
            uint32_t idoc[64], itf[64];
            uint32_t nimp = 0;
            for (uint32_t x = 0; x < term->n_posts; x++) {
                bposting_t *post = &term->posts[x];
                double f = (double)post->tf;
                double norm = (f * 2.2) /
                              (f + b->k_scratch[post->docid - b->docid_base]);
                float nf = (float)norm;
                uint32_t pos = 0;
                while (pos < nimp &&
                       (inorm[pos] > nf ||
                        (inorm[pos] == nf && idoc[pos] < post->docid)))
                    pos++;
                if (pos >= 64)
                    continue;
                uint32_t top = nimp < 64 ? nimp : 63;
                for (uint32_t y = top; y > pos; y--) {
                    inorm[y] = inorm[y - 1];
                    idoc[y] = idoc[y - 1];
                    itf[y] = itf[y - 1];
                }
                inorm[pos] = nf;
                idoc[pos] = post->docid;
                itf[pos] = post->tf;
                if (nimp < 64)
                    nimp++;
            }
            uint8_t chdr[4];
            px_put_u32le(chdr, nimp);
            if (px_buf_push(&impbuf, chdr, 4) != 0)
                goto done;
            for (uint32_t x = 0; x < nimp; x++) {
                uint8_t ent[8];
                px_put_u32le(ent, idoc[x]);
                px_put_u32le(ent + 4, itf[x]);
                if (px_buf_push(&impbuf, ent, 8) != 0)
                    goto done;
            }
        }
    }
    secs[n_secs].len = px_writer_tell(&w) - post_start;
    n_secs++;

    if (px_writer_align8(&w) != 0)
        goto done;
    secs[n_secs].offset = px_writer_tell(&w);
    memcpy(secs[n_secs].fourcc, "IMPC", 4);
    secs[n_secs].len = impbuf.len;
    if (px_writer_write(&w, impbuf.data, impbuf.len) != 0)
        goto done;
    n_secs++;

    if (px_writer_align8(&w) != 0)
        goto done;
    secs[n_secs].offset = px_writer_tell(&w);
    memcpy(secs[n_secs].fourcc, "TERM", 4);
    uint64_t term_start = px_writer_tell(&w);
    for (uint32_t base = 0; base < n_terms; base += PX_TERM_BLOCK) {
        uint32_t chunk = n_terms - base;
        if (chunk > PX_TERM_BLOCK)
            chunk = PX_TERM_BLOCK;
        bterm_t *first = sorted[base];
        occbuf.len = 0;
        uint8_t lh[4];
        px_put_u32le(lh, first->len);
        if (px_buf_push(&occbuf, lh, 4) != 0 ||
            px_buf_push(&occbuf, first->term, first->len) != 0)
            goto done;
        px_put_u32le(lh, chunk);
        if (px_buf_push(&occbuf, lh, 4) != 0)
            goto done;
        const char *prev = first->term;
        uint32_t prev_len = first->len;
        for (uint32_t x = 0; x < chunk; x++) {
            bterm_t *term = sorted[base + x];
            uint32_t limit = prev_len < term->len ? prev_len : term->len;
            uint32_t shared = 0;
            while (shared < limit && prev[shared] == term->term[shared])
                shared++;
            uint32_t suffix_len = term->len - shared;
            uint8_t eh[2];
            eh[0] = (uint8_t)shared;
            eh[1] = (uint8_t)suffix_len;
            uint8_t fx[12];
            px_put_u32le(fx + 0, term->n_posts);
            px_put_u32le(fx + 4, (uint32_t)post_off[base + x]);
            px_put_u32le(fx + 8, (uint32_t)post_len[base + x]);
            if (px_buf_push(&occbuf, eh, 2) != 0 ||
                px_buf_push(&occbuf, term->term + shared, suffix_len) != 0 ||
                px_buf_push(&occbuf, fx, 12) != 0)
                goto done;
            prev = term->term;
            prev_len = term->len;
        }
        if (px_writer_write(&w, occbuf.data, occbuf.len) != 0)
            goto done;
    }
    secs[n_secs].len = px_writer_tell(&w) - term_start;
    n_secs++;

    /* DELE (optional): tombstone bitmap over local docids */
    if (b->n_deleted > 0) {
        if (px_writer_align8(&w) != 0)
            goto done;
        secs[n_secs].offset = px_writer_tell(&w);
        memcpy(secs[n_secs].fourcc, "DELE", 4);
        uint32_t nbytes = (b->n_docs + 7) / 8;
        secs[n_secs].len = nbytes;
        for (uint32_t bi = 0; bi < nbytes; bi++) {
            uint8_t byte = (b->deleted && (bi * 8) < b->deleted_cap_docs)
                               ? b->deleted[bi]
                               : 0;
            if (px_writer_write(&w, &byte, 1) != 0)
                goto done;
        }
        n_secs++;
    }

    if (px_writer_align8(&w) != 0)
        goto done;
    {
        px_header_t hdr;
        memset(&hdr, 0, sizeof hdr);
        memcpy(hdr.magic, PX_MAGIC, 4);
        hdr.version = PX_VERSION;
        hdr.flags = (uint8_t)(b->flags & 0xFFu);
        hdr.section_count = (uint16_t)n_secs;
        hdr.header_len = PX_HEADER_LEN;
        hdr.field_a = b->n_docs;
        hdr.field_b = n_terms;
        hdr.field_c = b->total_tokens;
        px_put_u64le(hdr.reserved, b->docid_base);
        if (px_writer_finish(&w, &hdr, secs, n_secs) == 0)
            rc = PIDX_OK;
        w_live = 0; /* finish closed the file either way */
    }

done:
    if (w_live && w.fp)
        fclose(w.fp);
    free(post_off);
    free(post_len);
    free(sorted);
    px_buf_free(&block);
    px_buf_free(&occbuf);
    px_buf_free(&impbuf);
    pidx_builder_free(b);
    return rc;
}

/* ---------------------------------------------------------------- reader */

struct pidx_reader {
    const uint8_t *base;
    size_t map_len;
    int fd;
    px_section_t secs[PX_MAX_SECTIONS];
    uint32_t n_secs;
    uint64_t doc_count, term_count, total_tokens;
    uint32_t *block_offs;
    const char **block_first;
    uint32_t *block_first_len;
    uint32_t n_blocks;
    /* Lazy per-term suffix maxima of block_max_norm: computed on first
     * multi-term query touching the term, then cached (mutex-guarded).
     * Open therefore never scans POST. suffix[i][j] = max norm over
     * blocks j..end of term i. */
    float **term_suffix;
    pthread_mutex_t idx_mu;
    int idx_mu_ready;
    _Atomic int term_index_built;
    uint32_t *imp_off; /* per-term offset into IMPC section */
    uint32_t *imp_cnt;
    uint64_t imp_sec_off;
    _Atomic int imp_built;
    uint32_t *doc_lens; /* lazily materialized token_len per doc */
    _Atomic int doc_lens_built;
    uint32_t *term_suffix_blocks;
    uint8_t *term_suffix_state;
    pthread_mutex_t suffix_mu;
    int suffix_mu_ready;
    uint64_t docid_base;
    const uint8_t *dele; /* DELE bitmap or NULL */
    uint64_t dele_len;
};

static const px_section_t *reader_section(const pidx_reader *r,
                                          const char *fourcc) {
    for (uint32_t i = 0; i < r->n_secs; i++)
        if (memcmp(r->secs[i].fourcc, fourcc, 4) == 0)
            return &r->secs[i];
    return NULL;
}

static int reader_is_deleted(const pidx_reader *r, uint32_t docid) {
    if (!r->dele)
        return 0;
    uint64_t byte_idx = docid / 8;
    if (byte_idx >= r->dele_len)
        return 0;
    return (r->dele[byte_idx] >> (docid % 8)) & 1u;
}

static int term_cmp_slice(const char *a, uint32_t a_len, const char *b,
                          uint32_t b_len) {
    uint32_t m = a_len < b_len ? a_len : b_len;
    int c = memcmp(a, b, m);
    if (c != 0)
        return c;
    if (a_len == b_len)
        return 0;
    return a_len < b_len ? -1 : 1;
}

typedef struct {
    uint32_t df;
    uint64_t post_off;
    uint64_t post_len;
    uint32_t ordinal;
} term_meta_t;

/* Decode one TERM block entry x (0-based within block) reconstructing
 * the term into buf (capacity PX_TERM_MAX+1). Returns 0 on success. */
static int decode_term_block_entry(const pidx_reader *r, uint32_t block_off,
                                   uint32_t x, char *buf, uint32_t *out_len,
                                   term_meta_t *meta) {
    const px_section_t *term_sec = reader_section(r, "TERM");
    if (!term_sec)
        return -1;
    uint64_t sec_end = term_sec->offset + term_sec->len;
    const uint8_t *p = r->base + block_off;
    const uint8_t *end = r->base + sec_end;
    if (p + 4 > end)
        return -1;
    uint32_t first_len = px_get_u32le(p);
    p += 4;
    if (p + first_len + 4 > end || first_len > PX_TERM_MAX)
        return -1;
    memcpy(buf, p, first_len);
    uint32_t cur_len = first_len;
    p += first_len;
    uint32_t n = px_get_u32le(p);
    p += 4;
    if (x >= n)
        return -1;
    for (uint32_t i = 0; i <= x; i++) {
        if (p + 2 > end)
            return -1;
        uint32_t shared = p[0];
        uint32_t suffix_len = p[1];
        p += 2;
        if (p + suffix_len + 12 > end || shared > cur_len ||
            shared + suffix_len > PX_TERM_MAX)
            return -1;
        if (i == x) {
            memcpy(buf + shared, p, suffix_len);
            *out_len = shared + suffix_len;
            p += suffix_len;
            meta->df = px_get_u32le(p);
            meta->post_off = px_get_u32le(p + 4);
            meta->post_len = px_get_u32le(p + 8);
            meta->ordinal = 0; /* filled by caller */
            buf[*out_len] = '\0';
            return 0;
        }
        /* advance reconstruction to entry i's term */
        memcpy(buf + shared, p, suffix_len);
        cur_len = shared + suffix_len;
        buf[cur_len] = '\0';
        p += suffix_len + 12;
    }
    return -1;
}

static int ensure_term_index(pidx_reader *r);

static int reader_lookup_term(const pidx_reader *r, const char *term,
                              uint32_t len, term_meta_t *out) {
    /* const-cast: lazy cache fill under mutex (reader is logically
     * immutable; the index is built once and then read-only). */
    if (ensure_term_index((pidx_reader *)r) != 0)
        return -1;
    if (r->n_blocks == 0)
        return -1;
    /* last block whose first term <= query term */
    uint32_t lo = 0, hi = r->n_blocks;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        int c = term_cmp_slice(r->block_first[mid], r->block_first_len[mid],
                               term, len);
        if (c <= 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (lo == 0)
        return -1;
    uint32_t blk = lo - 1;
    char buf[PX_TERM_MAX + 1];
    /* block term count: last block may be short; decode until mismatch */
    for (uint32_t x = 0; x < PX_TERM_BLOCK; x++) {
        uint32_t tlen = 0;
        term_meta_t meta;
        if (decode_term_block_entry(r, r->block_offs[blk], x, buf, &tlen,
                                    &meta) != 0)
            return -1;
        int c = term_cmp_slice(buf, tlen, term, len);
        if (c == 0) {
            meta.ordinal = blk * PX_TERM_BLOCK + x;
            *out = meta;
            return 0;
        }
        if (c > 0)
            return -1;
    }
    return -1;
}

/* Lazily build the term-block directory on first lookup (lean open:
 * pidx_open never walks TERM). Mutex-guarded; callers hold no lock. */
static int ensure_term_index(pidx_reader *r) {
    if (atomic_load_explicit(&r->term_index_built, memory_order_acquire))
        return 0;
    pthread_mutex_lock(&r->idx_mu);
    if (r->term_index_built) {
        pthread_mutex_unlock(&r->idx_mu);
        return 0;
    }
    int rc = -1;
    const px_section_t *term_sec = reader_section(r, "TERM");
    if (!term_sec)
        goto done;
    uint32_t cap_blocks =
        (uint32_t)((r->term_count + PX_TERM_BLOCK - 1) / PX_TERM_BLOCK);
    if (cap_blocks == 0)
        cap_blocks = 1;
    r->block_offs = (uint32_t *)malloc(cap_blocks * sizeof(uint32_t));
    r->block_first = (const char **)malloc(cap_blocks * sizeof(char *));
    r->block_first_len =
        (uint32_t *)malloc(cap_blocks * sizeof(uint32_t));
    if (!r->block_offs || !r->block_first || !r->block_first_len)
        goto done;
    {
        uint64_t pos = term_sec->offset;
        uint64_t sec_end = term_sec->offset + term_sec->len;
        uint32_t nb = 0;
        while (pos < sec_end) {
            if (pos + 4 > sec_end)
                goto done;
            uint32_t first_len = px_get_u32le(r->base + pos);
            if (first_len > PX_TERM_MAX ||
                pos + 4 + first_len + 4 > sec_end)
                goto done;
            r->block_offs[nb] = (uint32_t)pos;
            r->block_first[nb] = (const char *)(r->base + pos + 4);
            r->block_first_len[nb] = first_len;
            nb++;
            pos += 4 + first_len;
            uint32_t n = px_get_u32le(r->base + pos);
            pos += 4;
            for (uint32_t x = 0; x < n; x++) {
                if (pos + 2 > sec_end)
                    goto done;
                uint32_t suffix_len = r->base[pos + 1];
                pos += 2 + suffix_len + 12;
                if (pos > sec_end)
                    goto done;
            }
        }
        r->n_blocks = nb;
    }
    atomic_store_explicit(&r->term_index_built, 1, memory_order_release);
    rc = 0;
done:
    pthread_mutex_unlock(&r->idx_mu);
    return rc;
}

/* Lazily materialize per-doc token lengths into a flat array so the
 * scoring loop never chases DOCS entries through the mapping. */
static int ensure_doc_lens(pidx_reader *r) {
    if (atomic_load_explicit(&r->doc_lens_built, memory_order_acquire))
        return 0;
    pthread_mutex_lock(&r->idx_mu);
    if (r->doc_lens_built) {
        pthread_mutex_unlock(&r->idx_mu);
        return 0;
    }
    int rc = -1;
    const px_section_t *docs_sec = reader_section(r, "DOCS");
    if (!docs_sec)
        goto done;
    r->doc_lens = (uint32_t *)malloc(
        (r->doc_count ? r->doc_count : 1) * sizeof(uint32_t));
    if (!r->doc_lens)
        goto done;
    for (uint64_t d = 0; d < r->doc_count; d++) {
        const uint8_t *ent = r->base + docs_sec->offset + d * PX_DOC_ENTRY;
        r->doc_lens[d] = px_get_u32le(ent + 8);
    }
    atomic_store_explicit(&r->doc_lens_built, 1, memory_order_release);
    rc = 0;
done:
    pthread_mutex_unlock(&r->idx_mu);
    return rc;
}

pidx_reader *pidx_open(const char *path, uint32_t flags, int *err) {
    int local_err = PIDX_OK;
    pidx_reader *r = NULL;
    if (!path) {
        local_err = PIDX_ERR_ARG;
        goto done;
    }
    r = (pidx_reader *)calloc(1, sizeof *r);
    if (!r) {
        local_err = PIDX_ERR_NOMEM;
        goto done;
    }
    r->fd = open(path, O_RDONLY);
    if (r->fd < 0) {
        local_err = PIDX_ERR_IO;
        goto done;
    }
    {
        struct stat st;
        if (fstat(r->fd, &st) != 0 ||
            st.st_size < (off_t)(PX_HEADER_LEN + 4)) {
            local_err = PIDX_ERR_FORMAT;
            goto done;
        }
        r->map_len = (size_t)st.st_size;
    }
    {
        void *map = mmap(NULL, r->map_len, PROT_READ, MAP_PRIVATE, r->fd, 0);
        if (map == MAP_FAILED) {
            local_err = PIDX_ERR_IO;
            goto done;
        }
        r->base = (const uint8_t *)map;
#if defined(MADV_RANDOM)
        /* Postings access is random by query; disable kernel readahead
         * (fidx lesson: MADV_RANDOM cut cold misses ~3x there). */
        madvise(r->base, r->map_len, MADV_RANDOM);
#endif
    }
    {
        px_header_t hdr;
        if (px_header_unpack(&hdr, r->base, r->map_len, PX_MAGIC) != 0 ||
            (hdr.version != PX_VERSION) ||
            hdr.header_len != PX_HEADER_LEN ||
            hdr.section_count == 0 || hdr.section_count > PX_MAX_SECTIONS ||
            hdr.total_len + 4 != r->map_len ||
            hdr.dir_offset > hdr.total_len ||
            hdr.dir_offset + (uint64_t)hdr.section_count * PX_DIR_ENTRY_LEN >
                hdr.total_len) {
            local_err = PIDX_ERR_FORMAT;
            goto done;
        }
        r->n_secs = hdr.section_count;
        r->doc_count = hdr.field_a;
        r->term_count = hdr.field_b;
        r->total_tokens = hdr.field_c;
        for (uint32_t i = 0; i < r->n_secs; i++) {
            const uint8_t *ent = r->base + hdr.dir_offset +
                                 (uint64_t)i * PX_DIR_ENTRY_LEN;
            memcpy(r->secs[i].fourcc, ent, 4);
            r->secs[i].offset = px_get_u64le(ent + 4);
            r->secs[i].len = px_get_u64le(ent + 12);
            if (r->secs[i].offset > hdr.total_len ||
                r->secs[i].offset + r->secs[i].len > hdr.total_len) {
                local_err = PIDX_ERR_FORMAT;
                goto done;
            }
        }
        if (flags & PIDX_OPEN_VERIFY_CRC) {
            uint32_t stored = px_get_u32le(r->base + hdr.total_len);
            uint32_t computed = px_crc32c(r->base, (size_t)hdr.total_len, 0);
            if (stored != computed) {
                local_err = PIDX_ERR_CRC;
                goto done;
            }
        }
    }
    /* lazy suffix cache allocation (no POST scan at open) */
    {
        uint32_t n_terms = (uint32_t)r->term_count;
        if (n_terms > 0) {
            r->term_suffix = (float **)calloc(n_terms, sizeof(float *));
            r->term_suffix_blocks =
                (uint32_t *)calloc(n_terms, sizeof(uint32_t));
            r->term_suffix_state = (uint8_t *)calloc(n_terms, 1);
            if (!r->term_suffix || !r->term_suffix_blocks ||
                !r->term_suffix_state) {
                local_err = PIDX_ERR_NOMEM;
                goto done;
            }
        }
        if (pthread_mutex_init(&r->suffix_mu, NULL) != 0) {
            local_err = PIDX_ERR_NOMEM;
            goto done;
        }
        r->suffix_mu_ready = 1;
        if (pthread_mutex_init(&r->idx_mu, NULL) != 0) {
            local_err = PIDX_ERR_NOMEM;
            goto done;
        }
        r->idx_mu_ready = 1;
        r->docid_base = px_get_u64le(r->base + 56);
    }
    if (err)
        *err = PIDX_OK;
    return r;

done:
    if (err)
        *err = local_err;
    if (r) {
        if (r->base)
            munmap((void *)r->base, r->map_len);
        if (r->fd >= 0)
            close(r->fd);
        free(r->block_offs);
        free(r->block_first);
        free(r->block_first_len);
        free(r->doc_lens);
    free(r->imp_off);
    free(r->imp_cnt);
    free(r->term_suffix_blocks);
        free(r->term_suffix_state);
        if (r->term_suffix) {
            for (uint64_t ti = 0; ti < r->term_count; ti++)
                free(r->term_suffix[ti]);
            free(r->term_suffix);
        }
        if (r->suffix_mu_ready)
            pthread_mutex_destroy(&r->suffix_mu);
        if (r->idx_mu_ready)
            pthread_mutex_destroy(&r->idx_mu);
        free(r);
    }
    return NULL;
}

void pidx_close(pidx_reader *r) {
    if (!r)
        return;
    if (r->base)
        munmap((void *)r->base, r->map_len);
    if (r->fd >= 0)
        close(r->fd);
    free(r->block_offs);
    free(r->block_first);
    free(r->block_first_len);
    free(r->doc_lens);
    free(r->imp_off);
    free(r->imp_cnt);
    free(r->term_suffix_blocks);
    free(r->term_suffix_state);
    if (r->term_suffix) {
        for (uint64_t ti = 0; ti < r->term_count; ti++)
            free(r->term_suffix[ti]);
        free(r->term_suffix);
    }
    if (r->suffix_mu_ready)
        pthread_mutex_destroy(&r->suffix_mu);
    if (r->idx_mu_ready)
        pthread_mutex_destroy(&r->idx_mu);
    free(r);
}

uint64_t pidx_docid_base(const pidx_reader *r) {
    return r ? r->docid_base : 0;
}

uint64_t pidx_doc_count(const pidx_reader *r) { return r ? r->doc_count : 0; }
uint64_t pidx_term_count(const pidx_reader *r) { return r ? r->term_count : 0; }
double pidx_avg_doc_len(const pidx_reader *r) {
    if (!r || r->doc_count == 0)
        return 0.0;
    return (double)r->total_tokens / (double)r->doc_count;
}

int pidx_doc(const pidx_reader *r, uint32_t docid, const char **path,
             uint32_t *path_len, const void **payload,
             uint32_t *payload_len, uint32_t *token_len) {
    if (!r || docid >= r->doc_count)
        return PIDX_ERR_ARG;
    const px_section_t *docs = reader_section(r, "DOCS");
    const px_section_t *strn = reader_section(r, "STRN");
    if (!docs || !strn)
        return PIDX_ERR_FORMAT;
    const uint8_t *ent = r->base + docs->offset + (uint64_t)docid * PX_DOC_ENTRY;
    uint32_t path_off = px_get_u32le(ent + 0);
    uint32_t plen = px_get_u32le(ent + 4);
    uint32_t tlen = px_get_u32le(ent + 8);
    uint32_t payload_off = px_get_u32le(ent + 12);
    uint32_t paylen = px_get_u32le(ent + 16);
    if ((uint64_t)path_off + plen > strn->len ||
        (uint64_t)payload_off + paylen > strn->len)
        return PIDX_ERR_FORMAT;
    if (path)
        *path = (const char *)(r->base + strn->offset + path_off);
    if (path_len)
        *path_len = plen;
    if (payload)
        *payload = (const void *)(r->base + strn->offset + payload_off);
    if (payload_len)
        *payload_len = paylen;
    if (token_len)
        *token_len = tlen;
    return PIDX_OK;
}

int pidx_term_df(const pidx_reader *r, const char *term, uint32_t *out_df) {
    if (!r || !term)
        return PIDX_ERR_ARG;
    term_meta_t meta;
    if (reader_lookup_term(r, term, (uint32_t)strlen(term), &meta) != 0) {
        if (out_df)
            *out_df = 0;
        return PIDX_OK;
    }
    if (out_df)
        *out_df = meta.df;
    return PIDX_OK;
}

/* -------------------------------------------------------------- scratch */

typedef struct {
    uint64_t block_off;
    uint64_t post_end;
    float block_max_norm;
    uint32_t n;
    uint32_t payload_len; /* total block payload (entries+occs) */
    uint32_t entry_len;   /* v3: entries-only prefix length */
    uint32_t first_doc, last_doc;
    uint32_t docs[PX_POST_BLOCK];
    uint32_t tfs[PX_POST_BLOCK];
    uint32_t pos;
    int decoded;
    int active;
    double idf;
    uint32_t blk_idx;
    uint32_t max_tf_v2;
    const float *suf_cache;
    uint32_t suf_nb;
    uint32_t ordinal;
    uint64_t *blk_total;
    uint64_t meta_post_off;
    uint64_t meta_post_len;
    pidx_query_metrics_t *metrics;
} cursor_t;

typedef struct {
    uint32_t docid;
    uint32_t gen;
    uint64_t mask;
    double score;
    uint8_t counted;
} seen_entry_t;

struct pidx_scratch {
    pidx_query_metrics_t metrics;
    uint64_t blk_total;
    seen_entry_t *seen;
    uint32_t seen_cap;
    uint32_t seen_gen;
    cursor_t cursors[PX_MAX_QUERY_TERMS];
    uint32_t n_cursors;
    pidx_hit *hits;
    uint32_t hits_cap;
    px_buf_t terms_buf; /* tokenized query terms, NUL-separated */
    uint32_t term_offs[PX_MAX_QUERY_TERMS];
    uint32_t term_lens[PX_MAX_QUERY_TERMS];
};

pidx_scratch *pidx_scratch_new(void) {
    return (pidx_scratch *)calloc(1, sizeof(pidx_scratch));
}

void pidx_scratch_free(pidx_scratch *s) {
    if (!s)
        return;
    free(s->hits);
    free(s->seen);
    px_buf_free(&s->terms_buf);
    free(s);
}

const pidx_query_metrics_t *pidx_scratch_metrics(const pidx_scratch *s) {
    static const pidx_query_metrics_t zero;
    return s ? &s->metrics : &zero;
}

void pidx_scratch_reset_metrics(pidx_scratch *s) {
    if (s)
        memset(&s->metrics, 0, sizeof s->metrics);
}


/* Lazily build (and cache) the suffix-maxima array for one term.
 * Returns a borrowed array of *n_blocks_out floats owned by the
 * reader, or NULL if allocation fails (callers then skip the
 * suffix bound for this query). Thread-safe via the reader mutex. */
static const float *reader_term_suffix(pidx_reader *r, uint32_t ordinal,
                                       const term_meta_t *meta,
                                       uint32_t *n_blocks_out,
                                       pidx_query_metrics_t *metrics) {
    *n_blocks_out = 0;
    if (ordinal >= r->term_count)
        return NULL;
    pthread_mutex_lock(&r->suffix_mu);
    if (r->term_suffix_state[ordinal]) {
        const float *out = r->term_suffix[ordinal];
        *n_blocks_out = r->term_suffix_blocks[ordinal];
        pthread_mutex_unlock(&r->suffix_mu);
        return out;
    }
    /* count blocks */
    uint32_t nb = 0;
    uint64_t off = meta->post_off;
    uint64_t end = meta->post_off + meta->post_len;
    while (off + PX_POST_HDR <= end) {
        uint32_t payload_len = px_get_u32le(r->base + off + 12) +
                               px_get_u32le(r->base + off + 16);
        nb++;
        off += PX_POST_HDR + payload_len;
    }
    float *arr = (float *)malloc((nb ? nb : 1) * sizeof(float));
    if (!arr) {
        pthread_mutex_unlock(&r->suffix_mu);
        return NULL;
    }
    uint32_t i = 0;
    off = meta->post_off;
    while (off + PX_POST_HDR <= end) {
        uint32_t payload_len = px_get_u32le(r->base + off + 12) +
                               px_get_u32le(r->base + off + 16);
        uint32_t bits = px_get_u32le(r->base + off + 4);
        memcpy(&arr[i++], &bits, 4);
        off += PX_POST_HDR + payload_len;
    }
    float run = 0.0f;
    for (uint32_t x = nb; x-- > 0;) {
        if (arr[x] > run)
            run = arr[x];
        arr[x] = run;
    }
    r->term_suffix[ordinal] = arr;
    r->term_suffix_blocks[ordinal] = nb;
    r->term_suffix_state[ordinal] = 1;
    if (metrics)
        metrics->suffix_terms_built++;
    pthread_mutex_unlock(&r->suffix_mu);
    *n_blocks_out = nb;
    return arr;
}

static double bm25_score(double idf, uint32_t tf, uint32_t doc_len,
                         double avg_len) {
    const double k1 = 1.2, b = 0.75;
    double dl = doc_len ? (double)doc_len : 1.0;
    double av = avg_len > 0.0 ? avg_len : 1.0;
    double f = (double)tf;
    return idf * (f * (k1 + 1.0)) / (f + k1 * (1.0 - b + b * dl / av));
}

/* Per-doc BM25 length normalization K = k1*(1-b+b*dl/avg), shared by
 * all terms scoring the same candidate doc. */
static double bm25_k(uint32_t doc_len, double avg_len) {
    double dl = doc_len ? (double)doc_len : 1.0;
    double av = avg_len > 0.0 ? avg_len : 1.0;
    return 1.2 * (0.25 + 0.75 * dl / av);
}

static double bm25_with_k(double idf, uint32_t tf, double k_norm) {
    double f = (double)tf;
    return idf * (f * 2.2) / (f + k_norm);
}

static int cursor_load_header(const pidx_reader *r, cursor_t *c) {
    if (c->block_off + PX_POST_HDR > c->post_end) {
        c->active = 0;
        return -1;
    }
    const uint8_t *p = r->base + c->block_off;
    {
        uint32_t bits = px_get_u32le(p + 4);
        memcpy(&c->block_max_norm, &bits, 4);
    }
    c->max_tf_v2 = px_get_u32le(p + 0);
    c->n = px_get_u32le(p + 8);
    c->entry_len = px_get_u32le(p + 12);
    c->payload_len = c->entry_len + px_get_u32le(p + 16);
    c->first_doc = px_get_u32le(p + 20);
    c->last_doc = px_get_u32le(p + 24);
    c->pos = 0;
    c->decoded = 0;
    c->active = 1;
    if (c->metrics)
        c->metrics->blocks_seen++;
    return 0;
}

static int cursor_decode(const pidx_reader *r, cursor_t *c) {
    if (c->decoded)
        return 0;
    const uint8_t *p = r->base + c->block_off + PX_POST_HDR;
    const uint8_t *end = p + c->entry_len;
    uint32_t gaps[PX_POST_BLOCK];
    uint32_t noccs[PX_POST_BLOCK];
    size_t used;
    const uint8_t *q = p;
    used = unpack_for(q, end, c->n ? c->n - 1 : 0, gaps);
    if (!used)
        return -1;
    q += used;
    size_t used2 = unpack_for(q, end, c->n, c->tfs);
    if (!used2)
        return -1;
    q += used2;
    used = unpack_for_skip(q, end, c->n);
    if (!used)
        return -1;
    (void)noccs;
    if (c->n) {
        c->docs[0] = c->first_doc;
        for (uint32_t i = 1; i < c->n; i++)
            c->docs[i] = c->docs[i - 1] + gaps[i - 1];
    }
    c->decoded = 1;
    if (c->metrics) {
        c->metrics->blocks_decoded++;
        c->metrics->postings_decoded += c->n;
    }
    return 0;
}

static void cursor_advance_block(const pidx_reader *r, cursor_t *c) {
    c->blk_idx++;
    if (c->blk_total)
        (*c->blk_total)++;
    c->block_off += PX_POST_HDR + c->payload_len;
    if (c->block_off >= c->post_end) {
        c->active = 0;
        return;
    }
    cursor_load_header(r, c);
    if (c->active)
        __builtin_prefetch(r->base + c->block_off + PX_POST_HDR, 0, 1);
}

static int cursor_advance_posting(const pidx_reader *r, cursor_t *c) {
    c->pos++;
    if (c->pos >= c->n) {
        cursor_advance_block(r, c);
        return c->active ? 0 : -1;
    }
    return 0;
}

/* Seek cursor to first posting >= target, jumping whole blocks by
 * header (no decode) when the block ends before target. */
static void cursor_seek_to(const pidx_reader *r, cursor_t *c,
                           uint32_t target) {
    while (c->active) {
        if (!c->decoded && target > c->last_doc) {
            cursor_advance_block(r, c);
            continue;
        }
        if (!c->decoded && cursor_decode(r, c) != 0) {
            c->active = 0;
            return;
        }
        while (c->pos < c->n && c->docs[c->pos] < target)
            c->pos++;
        if (c->pos < c->n)
            return;
        cursor_advance_block(r, c);
    }
}

static uint32_t cursor_cur_doc(const pidx_reader *r, cursor_t *c) {
    if (!c->active)
        return UINT32_MAX;
    if (!c->decoded && cursor_decode(r, c) != 0) {
        c->active = 0;
        return UINT32_MAX;
    }
    return c->docs[c->pos];
}


/* Block-max upper bound contribution of cursor c for a hypothetical
 * match at docid `cand` with the given document length. */
static double cursor_ub(const pidx_reader *r, const cursor_t *c,
                        uint32_t cand, uint32_t cand_len, double avg_len) {
    if (!c->active)
        return 0.0;
    (void)cand_len;
    (void)avg_len;
    if (cand <= c->last_doc) {
        return c->idf * (double)c->block_max_norm;
    }
    /* candidate is past this block: use the next block's bound */
    uint64_t next_off = c->block_off + PX_POST_HDR + c->payload_len;
    if (next_off + PX_POST_HDR > c->post_end)
        return 0.0;
    uint32_t bits = px_get_u32le(r->base + next_off + 4);
    float next_norm;
    memcpy(&next_norm, &bits, 4);
    return c->idf * (double)next_norm;
}

static int hits_push_min(pidx_scratch *s, uint32_t k, pidx_hit hit) {
    /* s->hits is a small unsorted top-k array managed by caller logic in
     * pidx_search; this helper only appends when below capacity. */
    (void)k;
    (void)hit;
    (void)s;
    return 0;
}

static int hit_worse(const pidx_hit *a, const pidx_hit *b) {
    /* true if a ranks below b (lower score, or equal score & higher id) */
    if (a->score != b->score)
        return a->score < b->score;
    return a->docid > b->docid;
}

static int topk_offer(pidx_scratch *s, uint32_t *n_hits, uint32_t k,
                      pidx_hit hit);
static void topk_sort(pidx_scratch *s, uint32_t n_hits);

/* Lazily index the IMPC section: per-term (offset,count) table.
 * Absent section -> imp_off stays NULL (phase 0 skipped). */
static int ensure_impact_index(pidx_reader *r) {
    if (atomic_load_explicit(&r->imp_built, memory_order_acquire))
        return r->imp_off ? 0 : -1;
    pthread_mutex_lock(&r->idx_mu);
    if (r->imp_built) {
        pthread_mutex_unlock(&r->idx_mu);
        return r->imp_off ? 0 : -1;
    }
    int rc = -1;
    const px_section_t *imp_sec = reader_section(r, "IMPC");
    if (!imp_sec)
        goto done;
    r->imp_off = (uint32_t *)malloc((r->term_count ? r->term_count : 1) *
                                    sizeof(uint32_t));
    r->imp_cnt = (uint32_t *)malloc((r->term_count ? r->term_count : 1) *
                                    sizeof(uint32_t));
    if (!r->imp_off || !r->imp_cnt)
        goto done;
    r->imp_sec_off = imp_sec->offset;
    {
        uint64_t pos = imp_sec->offset;
        uint64_t sec_end = imp_sec->offset + imp_sec->len;
        for (uint64_t t = 0; t < r->term_count; t++) {
            if (pos + 4 > sec_end)
                goto done;
            uint32_t cnt = px_get_u32le(r->base + pos);
            r->imp_off[t] = (uint32_t)(pos - imp_sec->offset);
            r->imp_cnt[t] = cnt;
            pos += 4 + (uint64_t)cnt * 8;
            if (pos > sec_end)
                goto done;
        }
    }
    rc = 0;
done:
    atomic_store_explicit(&r->imp_built, 1, memory_order_release);
    pthread_mutex_unlock(&r->idx_mu);
    return rc;
}

/* tf of `term` in docid via block-range scan (docid-ordered blocks). */
static int tf_at_doc(const pidx_reader *r, const term_meta_t *meta,
                     uint32_t docid, uint32_t *tf_out) {
    uint64_t off = meta->post_off;
    uint64_t end = meta->post_off + meta->post_len;
    while (off + PX_POST_HDR <= end) {
        const uint8_t *hdr = r->base + off;
        uint32_t n = px_get_u32le(hdr + 8);
        uint32_t entry_len = px_get_u32le(hdr + 12);
        uint32_t occ_len = px_get_u32le(hdr + 16);
        uint32_t first = px_get_u32le(hdr + 20);
        uint32_t last = px_get_u32le(hdr + 24);
        if (docid < first)
            return 0;
        if (docid <= last) {
            const uint8_t *ep = hdr + PX_POST_HDR;
            const uint8_t *eend = ep + entry_len;
            uint32_t gaps[PX_POST_BLOCK];
            uint32_t tfs_tmp[PX_POST_BLOCK];
            size_t used = unpack_for(ep, eend, n ? n - 1 : 0, gaps);
            if (!used)
                return -1;
            ep += used;
            used = unpack_for(ep, eend, n, tfs_tmp);
            if (!used)
                return -1;
            uint32_t docv = first;
            if (docv == docid) {
                *tf_out = tfs_tmp[0];
                return 1;
            }
            for (uint32_t i = 1; i < n; i++) {
                docv += gaps[i - 1];
                if (docv == docid) {
                    *tf_out = tfs_tmp[i];
                    return 1;
                }
                if (docv > docid)
                    return 0;
            }
            return 0;
        }
        off += PX_POST_HDR + entry_len + occ_len;
    }
    return 0;
}

int pidx_search(pidx_reader *r, pidx_scratch *s, const char *query,
                uint32_t k, pidx_hit *out, uint32_t *n_out) {
    if (!r || !s || !query || !out || !n_out || k == 0)
        return PIDX_ERR_ARG;
    *n_out = 0;
    pidx_scratch_reset_metrics(s);
    if (r->doc_count == 0 || r->term_count == 0)
        return PIDX_OK;
    double avg_len = pidx_avg_doc_len(r);
    double n_docs = (double)r->doc_count;

    /* tokenize query into views (same tokenizer, no line tracking):
     * reuse a stack buffer of views via the builder flag defaults. */
    px_buf_t *tb = &s->terms_buf;
    tb->len = 0;
    uint32_t n_terms = 0;
    {
        /* Minimal re-tokenization: walk raw tokens, emit full+snake+camel
         * lowercase views into terms_buf, dedup small arrays. */
        size_t i = 0, qlen = strlen(query);
        while (i < qlen && n_terms < PX_MAX_QUERY_TERMS) {
            unsigned char c = (unsigned char)query[i];
            if (!px_is_token_char(c)) {
                i++;
                continue;
            }
            size_t start = i;
            while (i < qlen && px_is_token_char((unsigned char)query[i]))
                i++;
            const char *raw = query + start;
            size_t len = i - start;
            /* collect views of this token into a small local list */
            const char *views[8];
            size_t view_lens[8];
            uint32_t n_views = 0;
            views[n_views] = raw;
            view_lens[n_views++] = len;
            size_t j = 0;
            int first = 1;
            while (j <= len) {
                size_t e = j;
                while (e < len && raw[e] != '_')
                    e++;
                if (!(first && e == len) && e > j && n_views < 8) {
                    views[n_views] = raw + j;
                    view_lens[n_views++] = e - j;
                }
                if (e > j) {
                    size_t starts[PX_TERM_MAX + 1];
                    uint32_t nseg = camel_starts(raw + j, e - j, starts);
                    if (nseg > 1) {
                        for (uint32_t si = 0; si < nseg && n_views < 8; si++) {
                            size_t ss = starts[si];
                            size_t se = (si + 1 < nseg) ? starts[si + 1]
                                                        : (e - j);
                            views[n_views] = raw + j + ss;
                            view_lens[n_views++] = se - ss;
                        }
                    }
                }
                first = 0;
                if (e >= len)
                    break;
                j = e + 1;
            }
            for (uint32_t v = 0; v < n_views; v++) {
                size_t vlen = view_lens[v];
                if (vlen < PX_TERM_MIN || vlen > PX_TERM_MAX)
                    continue;
                char low[PX_TERM_MAX + 1];
                for (size_t x = 0; x < vlen; x++)
                    low[x] = px_lower(views[v][x]);
                /* dedup against collected terms */
                int dup = 0;
                for (uint32_t t = 0; t < n_terms; t++) {
                    if (s->term_lens[t] == vlen &&
                        memcmp(tb->data + s->term_offs[t], low, vlen) == 0) {
                        dup = 1;
                        break;
                    }
                }
                if (dup)
                    continue;
                s->term_offs[n_terms] = (uint32_t)tb->len;
                s->term_lens[n_terms] = (uint32_t)vlen;
                if (px_buf_push(tb, low, vlen) != 0)
                    return PIDX_ERR_NOMEM;
                if (px_buf_push(tb, "", 1) != 0)
                    return PIDX_ERR_NOMEM;
                n_terms++;
                if (n_terms >= PX_MAX_QUERY_TERMS)
                    break;
            }
        }
    }
    if (n_terms == 0)
        return PIDX_OK;

    (void)ensure_doc_lens(r);
    /* resolve terms to cursors */
    s->blk_total = 0;
    s->n_cursors = 0;
    for (uint32_t t = 0; t < n_terms; t++) {
        const char *term = (const char *)(tb->data + s->term_offs[t]);
        term_meta_t meta;
        if (reader_lookup_term(r, term, s->term_lens[t], &meta) != 0)
            return PIDX_OK; /* AND semantics: missing term -> no hits */
        cursor_t *c = &s->cursors[s->n_cursors++];
        memset(c, 0, sizeof *c);
        c->block_off = meta.post_off;
        c->post_end = meta.post_off + meta.post_len;
        double df = (double)meta.df;
        c->idf = log(1.0 + (n_docs - df + 0.5) / (df + 0.5));
        c->ordinal = meta.ordinal;
        c->meta_post_off = meta.post_off;
        c->meta_post_len = meta.post_len;
        c->metrics = &s->metrics;
        c->blk_total = &s->blk_total;
        s->metrics.terms_resolved++;
        if (cursor_load_header(r, c) != 0)
            return PIDX_OK;
    }

    /* top-k maintenance in scratch hits array (unsorted, k small) */
    if (s->hits_cap < k) {
        pidx_hit *nh = (pidx_hit *)realloc(s->hits, k * sizeof *nh);
        if (!nh)
            return PIDX_ERR_NOMEM;
        s->hits = nh;
        s->hits_cap = k;
    }
    uint32_t n_hits = 0;
    double theta = -1.0;
    /* Phase 0 (impact-head seeding): score the union of per-term
     * top-impact lists first (seek-filling missing terms via
     * tf_at_doc), seeding the top-k and a strong theta before the
     * docid-ordered WAND loop starts pruning. Results are exact:
     * phase-0 docs are fully scored real candidates, and the main
     * loop still visits every other doc (skipping phase-0 docs it
     * re-scores harmlessly — topk_offer dedups by replacement: a
     * doc scored twice yields the same hit, inserted once because
     * the second insert sees an equal score already present...
     * (guarded by the seen-counted flag below). */
    int phase0_ran = 0;
    if (ensure_impact_index(r) == 0 && r->imp_off) {
        phase0_ran = 1;
        uint32_t need = n_terms * 64 * 4;
        if (need < 1024)
            need = 1024;
        if (s->seen_cap < need) {
            uint32_t ncap = s->seen_cap ? s->seen_cap : 1024;
            while (ncap < need)
                ncap *= 2;
            seen_entry_t *ns =
                (seen_entry_t *)calloc(ncap, sizeof *ns);
            if (ns) {
                free(s->seen);
                s->seen = ns;
                s->seen_cap = ncap;
                s->seen_gen = 0;
            }
        }
        if (s->seen) {
            s->seen_gen++;
            if (s->seen_gen == 0) {
                memset(s->seen, 0, s->seen_cap * sizeof *s->seen);
                s->seen_gen = 1;
            }
            uint64_t all_mask0 =
                (n_terms >= 64) ? UINT64_MAX : ((1ULL << n_terms) - 1ULL);
            uint32_t smask = s->seen_cap - 1;
            /* pass 1: impact contributions */
            for (uint32_t ci = 0; ci < s->n_cursors; ci++) {
                cursor_t *c = &s->cursors[ci];
                uint32_t base =
                    (uint32_t)(r->imp_sec_off + r->imp_off[c->ordinal]);
                uint32_t cnt = r->imp_cnt[c->ordinal];
                double k_cache[1];
                (void)k_cache;
                for (uint32_t e = 0; e < cnt; e++) {
                    uint32_t docid = px_get_u32le(r->base + base + 4 + e * 8);
                    uint32_t tfv = px_get_u32le(r->base + base + 8 + e * 8);
                    if (reader_is_deleted(r, docid))
                        continue;
                    uint32_t at = (docid * 2654435761u) & smask;
                    while (s->seen[at].gen == s->seen_gen &&
                           s->seen[at].docid != docid)
                        at = (at + 1) & smask;
                    seen_entry_t *en = &s->seen[at];
                    if (en->gen != s->seen_gen) {
                        en->gen = s->seen_gen;
                        en->docid = docid;
                        en->mask = 0;
                        en->score = 0.0;
                        en->counted = 0;
                    }
                    if (!(en->mask & (1ULL << ci))) {
                        en->mask |= (1ULL << ci);
                        en->score += bm25_with_k(
                            c->idf, tfv,
                            bm25_k(r->doc_lens ? r->doc_lens[docid] : 1,
                                   avg_len));
                    }
                }
            }
            /* pass 2: seek-fill missing terms for partial docs */
            for (uint32_t si = 0; si < s->seen_cap; si++) {
                seen_entry_t *en = &s->seen[si];
                if (en->gen != s->seen_gen || en->mask == all_mask0)
                    continue;
                for (uint32_t ci = 0; ci < s->n_cursors; ci++) {
                    if (en->mask & (1ULL << ci))
                        continue;
                    cursor_t *c = &s->cursors[ci];
                    term_meta_t m;
                    m.df = 0;
                    m.post_off = c->meta_post_off;
                    m.post_len = c->meta_post_len;
                    m.ordinal = c->ordinal;
                    uint32_t tfv = 0;
                    if (tf_at_doc(r, &m, en->docid, &tfv) == 1) {
                        en->mask |= (1ULL << ci);
                        en->score += bm25_with_k(
                            c->idf, tfv,
                            bm25_k(r->doc_lens ? r->doc_lens[en->docid] : 1,
                                   avg_len));
                    }
                }
            }
            /* pass 3: insert complete docs into top-k, seed theta */
            for (uint32_t si = 0; si < s->seen_cap; si++) {
                seen_entry_t *en = &s->seen[si];
                if (en->gen != s->seen_gen || en->mask != all_mask0)
                    continue;
                en->counted = 1;
                s->metrics.docs_scored++;
                pidx_hit hit;
                hit.docid = en->docid;
                hit.score = (float)en->score;
                if (topk_offer(s, &n_hits, k, hit) != 0)
                    return PIDX_ERR_NOMEM;
            }
            if (n_hits >= k) {
                pidx_hit worst = s->hits[0];
                for (uint32_t x = 1; x < n_hits; x++)
                    if (hit_worse(&s->hits[x], &worst))
                        worst = s->hits[x];
                theta = (double)worst.score;
            }
        }
    }
    /* attempt gates: suffix/range checks only re-run when the cursor
     * block state or the hit count changed since the last attempt */
    uint64_t last_suffix_sig = UINT64_MAX;
    uint32_t last_suffix_hits = UINT32_MAX;
    uint32_t last_cand_len_doc = UINT32_MAX;
    uint32_t last_cand_len = 0;

    /* Single-term fast path: header-only block skipping. The block
     * bound (idf * block_max_norm) is a true per-block score upper
     * bound, so blocks at or below theta are skipped undecoded. */
    if (s->n_cursors == 1) {
        cursor_t *c = &s->cursors[0];
        const px_section_t *docs_sec = reader_section(r, "DOCS");
        while (c->active) {
            if (n_hits >= k && c->idf * (double)c->block_max_norm <= theta) {
                s->metrics.blocks_skipped++;
                cursor_advance_block(r, c);
                continue;
            }
            if (cursor_decode(r, c) != 0)
                break;
            for (uint32_t i = 0; i < c->n; i++) {
                uint32_t docid = c->docs[i];
                if (reader_is_deleted(r, docid))
                    continue;
                if (phase0_ran) {
                    uint32_t sm = s->seen_cap - 1;
                    uint32_t at = (docid * 2654435761u) & sm;
                    while (s->seen[at].gen == s->seen_gen &&
                           s->seen[at].docid != docid)
                        at = (at + 1) & sm;
                    if (s->seen[at].gen == s->seen_gen &&
                        s->seen[at].counted)
                        continue; /* already inserted by phase 0 */
                }
                s->metrics.docs_scored++;
                uint32_t dlen = r->doc_lens
                                    ? r->doc_lens[docid]
                                    : px_get_u32le(r->base + docs_sec->offset +
                                                   (uint64_t)docid * PX_DOC_ENTRY + 8);
                double sc = bm25_score(c->idf, c->tfs[i], dlen, avg_len);
                pidx_hit hit;
                hit.docid = docid;
                hit.score = (float)sc;
                if (n_hits < k) {
                    s->hits[n_hits++] = hit;
                } else {
                    uint32_t worst_i = 0;
                    for (uint32_t x = 1; x < n_hits; x++)
                        if (hit_worse(&s->hits[x], &s->hits[worst_i]))
                            worst_i = x;
                    if (hit_worse(&s->hits[worst_i], &hit))
                        s->hits[worst_i] = hit;
                }
                if (n_hits >= k) {
                    pidx_hit worst = s->hits[0];
                    for (uint32_t x = 1; x < n_hits; x++)
                        if (hit_worse(&s->hits[x], &worst))
                            worst = s->hits[x];
                    theta = (double)worst.score;
                }
            }
            cursor_advance_block(r, c);
        }
        for (uint32_t i = 1; i < n_hits; i++) {
            pidx_hit key = s->hits[i];
            uint32_t j = i;
            while (j > 0 && hit_worse(&s->hits[j - 1], &key)) {
                s->hits[j] = s->hits[j - 1];
                j--;
            }
            s->hits[j] = key;
        }
        memcpy(out, s->hits, n_hits * sizeof *out);
        *n_out = n_hits;
        return PIDX_OK;
    }

    for (;;) {
        /* Header-first candidate: for undecoded blocks first_doc is
         * the exact next docid, so the minimum lower bound is the
         * exact next candidate — no block decode needed to find it. */
        uint32_t cand = UINT32_MAX;
        int any_active = 0;
        int any_inactive = 0;
        uint32_t victim_lb = UINT32_MAX;
        for (uint32_t ci = 0; ci < s->n_cursors; ci++) {
            cursor_t *c = &s->cursors[ci];
            if (!c->active) {
                any_inactive = 1;
                continue;
            }
            any_active = 1;
            uint32_t d = (c->decoded && c->pos < c->n) ? c->docs[c->pos]
                                                       : c->first_doc;
            if (d < cand) {
                cand = d;
                victim_lb = ci;
            }
        }
        if (!any_active || cand == UINT32_MAX || any_inactive)
            break; /* AND impossible once any term exhausts */

        uint32_t cand_len;
        if (r->doc_lens) {
            cand_len = r->doc_lens[cand];
        } else if (cand == last_cand_len_doc) {
            cand_len = last_cand_len;
        } else {
            const px_section_t *docs_sec = reader_section(r, "DOCS");
            const uint8_t *ent =
                r->base + docs_sec->offset + (uint64_t)cand * PX_DOC_ENTRY;
            cand_len = px_get_u32le(ent + 8);
            last_cand_len_doc = cand;
            last_cand_len = cand_len;
        }
        int cand_deleted = 0;
        if (r->dele) {
            uint64_t db = cand >> 3;
            cand_deleted = db < r->dele_len &&
                           ((r->dele[db] >> (cand & 7)) & 1u);
        }
        if (cand_deleted) {
            for (uint32_t ci = 0; ci < s->n_cursors; ci++) {
                cursor_t *c = &s->cursors[ci];
                if (c->active && cursor_cur_doc(r, c) == cand)
                    cursor_advance_posting(r, c);
            }
            continue;
        }

        /* suffix-max early exit (lazily built per term): no remaining
         * doc in any term can beat theta — terminate undecoded.
         * Gated on block-state/hit-count change (bounds only shrink
         * as blocks advance; theta only grows with new hits). */
        int suffix_check = 0;
        if (n_hits >= k) {
            uint64_t blk_sig = s->blk_total;
            suffix_check = (blk_sig != last_suffix_sig ||
                            n_hits != last_suffix_hits);
            if (suffix_check) {
                last_suffix_sig = blk_sig;
                last_suffix_hits = n_hits;
            }
        }
        if (n_hits >= k && suffix_check) {
            double ub_rem = 0.0;
            int suffix_ok = 1;
            for (uint32_t ci = 0; ci < s->n_cursors; ci++) {
                cursor_t *c = &s->cursors[ci];
                if (!c->active)
                    continue;
                if (!c->suf_cache) {
                    term_meta_t m;
                    m.df = 0;
                    m.post_off = c->meta_post_off;
                    m.post_len = c->meta_post_len;
                    m.ordinal = c->ordinal;
                    c->suf_cache = reader_term_suffix(r, c->ordinal, &m,
                                                      &c->suf_nb, &s->metrics);
                    if (!c->suf_cache) {
                        suffix_ok = 0;
                        break;
                    }
                }
                if (c->blk_idx >= c->suf_nb) {
                    suffix_ok = 0;
                    break;
                }
                ub_rem += c->idf * (double)c->suf_cache[c->blk_idx];
            }
            if (suffix_ok && ub_rem <= theta)
                break;
        }

        /* WAND pivot (classic form): order cursors by current doc;
         * per-term bound = suffix-max score from its current block
         * onward (valid for every remaining doc of that term, unlike
         * range bounds which grow with the evaluated doc — the
         * prefix argument needs doc-independent bounds). First
         * prefix whose bound sum exceeds theta pivots at its term's
         * doc P: every doc < P is absent from pivot-and-later terms
         * (their current docs are >= P), so its score is at most the
         * pre-pivot prefix sum (<= theta) — seek pre-pivot cursors
         * straight to P. If no prefix exceeds theta, stop. */
        if (n_hits >= k && victim_lb != UINT32_MAX) {
            uint32_t ord[PX_MAX_QUERY_TERMS];
            uint32_t lbs[PX_MAX_QUERY_TERMS];
            uint32_t nord = 0;
            for (uint32_t ci = 0; ci < s->n_cursors; ci++) {
                cursor_t *c = &s->cursors[ci];
                if (!c->active)
                    continue;
                ord[nord] = ci;
                lbs[nord] = (c->decoded && c->pos < c->n) ? c->docs[c->pos]
                                                           : c->first_doc;
                nord++;
            }
            for (uint32_t a = 1; a < nord; a++) {
                uint32_t key_o = ord[a], key_l = lbs[a];
                uint32_t b = a;
                while (b > 0 && lbs[b - 1] > key_l) {
                    ord[b] = ord[b - 1];
                    lbs[b] = lbs[b - 1];
                    b--;
                }
                ord[b] = key_o;
                lbs[b] = key_l;
            }
            int pivot = -1;
            double prefix_ub = 0.0;
            int bounds_ok = 1;
            for (uint32_t j = 0; j < nord; j++) {
                cursor_t *c = &s->cursors[ord[j]];
                if (!c->suf_cache) {
                    term_meta_t m;
                    m.df = 0;
                    m.post_off = c->meta_post_off;
                    m.post_len = c->meta_post_len;
                    m.ordinal = c->ordinal;
                    c->suf_cache = reader_term_suffix(r, c->ordinal, &m,
                                                      &c->suf_nb, &s->metrics);
                    if (!c->suf_cache) {
                        bounds_ok = 0;
                        break;
                    }
                }
                if (c->blk_idx >= c->suf_nb) {
                    bounds_ok = 0;
                    break;
                }
                prefix_ub += c->idf * (double)c->suf_cache[c->blk_idx];
                if (prefix_ub > theta) {
                    pivot = (int)j;
                    break;
                }
            }
            if (bounds_ok && pivot < 0)
                break; /* no remaining doc can beat theta */
            if (bounds_ok && pivot > 0) {
                uint32_t pdoc = lbs[pivot];
                int advanced = 0;
                for (int j = 0; j < pivot; j++) {
                    cursor_t *c = &s->cursors[ord[j]];
                    uint32_t before_off = c->block_off;
                    cursor_seek_to(r, c, pdoc);
                    if (c->block_off != before_off)
                        advanced = 1;
                }
                if (advanced)
                    continue;
                /* no block movement: fall through to exact scoring */
            }
        }

        /* block-max pruning: if the upper bound cannot beat theta,
         * skip the whole current block of the weakest covering cursor */
        int pruned = 0;
        if (n_hits >= k) {
            double ub = 0.0;
            double contribs[PX_MAX_QUERY_TERMS];
            for (uint32_t ci = 0; ci < s->n_cursors; ci++) {
                contribs[ci] = cursor_ub(r, &s->cursors[ci], cand, cand_len,
                                         avg_len);
                ub += contribs[ci];
            }
            if (ub <= theta) {
                uint32_t victim = UINT32_MAX;
                double worst = 0.0;
                for (uint32_t ci = 0; ci < s->n_cursors; ci++) {
                    cursor_t *c = &s->cursors[ci];
                    if (!c->active)
                        continue;
                    if (cursor_cur_doc(r, c) == cand &&
                        (victim == UINT32_MAX || contribs[ci] < worst)) {
                        victim = ci;
                        worst = contribs[ci];
                    }
                }
                if (victim != UINT32_MAX) {
                    s->metrics.blocks_skipped++;
                    cursor_advance_block(r, &s->cursors[victim]);
                    pruned = 1;
                }
            }
        }
        if (pruned)
            continue;

        /* Fused scoring+advance pass: seek each cursor to cand,
         * score and advance the matching ones in the same pass.
         * Unmatched cursors stay put (their doc is > cand); matched
         * ones move past cand, guaranteeing progress. */
        double score = 0.0;
        double cand_k = bm25_k(cand_len, avg_len);
        int all = 1;
        for (uint32_t ci = 0; ci < s->n_cursors; ci++) {
            cursor_t *c = &s->cursors[ci];
            if (!c->active) {
                all = 0;
                continue;
            }
            if (!(c->decoded && c->pos < c->n && c->docs[c->pos] == cand))
                cursor_seek_to(r, c, cand);
            /* seek guarantees decoded when active */
            if (!c->active || !c->decoded || c->docs[c->pos] != cand) {
                all = 0;
                continue;
            }
            score += bm25_with_k(c->idf, c->tfs[c->pos], cand_k);
            cursor_advance_posting(r, c);
        }
        if (all && phase0_ran) {
            uint32_t sm = s->seen_cap - 1;
            uint32_t at = (cand * 2654435761u) & sm;
            while (s->seen[at].gen == s->seen_gen &&
                   s->seen[at].docid != cand)
                at = (at + 1) & sm;
            if (s->seen[at].gen == s->seen_gen && s->seen[at].counted)
                all = 0; /* already inserted by phase 0 */
        }
        if (all) {
            s->metrics.docs_scored++;
            pidx_hit hit;
            hit.docid = cand;
            hit.score = (float)score;
            int inserted = 0;
            if (n_hits >= k && (double)hit.score <= theta) {
                /* cannot displace the current worst (ties lose by
                 * ascending docid traversal): skip the heap scan */
            } else if (n_hits < k) {
                s->hits[n_hits++] = hit;
                inserted = 1;
            } else {
                /* replace the worst current hit if this one is better */
                uint32_t worst_i = 0;
                for (uint32_t x = 1; x < n_hits; x++)
                    if (hit_worse(&s->hits[x], &s->hits[worst_i]))
                        worst_i = x;
                if (hit_worse(&s->hits[worst_i], &hit)) {
                    s->hits[worst_i] = hit;
                    inserted = 1;
                }
            }
            if (inserted && n_hits >= k) {
                /* theta = worst hit score; pruning with <= is safe
                 * because candidates are visited in ascending docid
                 * order, so a tied later candidate would lose the
                 * docid tiebreak anyway. */
                pidx_hit worst;
                worst = s->hits[0];
                for (uint32_t x = 1; x < n_hits; x++)
                    if (hit_worse(&s->hits[x], &worst))
                        worst = s->hits[x];
                theta = (double)worst.score;
            }
        }
    }

    /* sort hits: score desc, docid asc (insertion sort, k is small) */
    for (uint32_t i = 1; i < n_hits; i++) {
        pidx_hit key = s->hits[i];
        uint32_t j = i;
        while (j > 0 && hit_worse(&s->hits[j - 1], &key)) {
            s->hits[j] = s->hits[j - 1];
            j--;
        }
        s->hits[j] = key;
    }
    /* hit_worse(a,b) means a ranks strictly below b; the insertion above
     * moves elements greater-than key rightwards, yielding best-first. */
    memcpy(out, s->hits, n_hits * sizeof *out);
    *n_out = n_hits;
    (void)hits_push_min;
    return PIDX_OK;
}

/* Decode occurrences (seq,line) of `meta`'s term posting list for one
 * doc. Returns 1 if found. seqs_out/lines_out may be NULL (count only
 * via returned values through caller arrays when non-NULL). */
static int decode_doc_occs(const pidx_reader *r, const term_meta_t *meta,
                           uint32_t docid, uint32_t *seqs_out,
                           uint32_t *lines_out, uint32_t cap,
                           uint32_t *n_out) {
    *n_out = 0;
    uint64_t off = meta->post_off;
    uint64_t end = meta->post_off + meta->post_len;
    while (off + PX_POST_HDR <= end) {
        const uint8_t *hdr = r->base + off;
        uint32_t n = px_get_u32le(hdr + 8);
        uint32_t entry_len = px_get_u32le(hdr + 12);
        uint32_t payload_len = entry_len + px_get_u32le(hdr + 16);
        uint32_t first = px_get_u32le(hdr + 20);
        uint32_t last = px_get_u32le(hdr + 24);
        const uint8_t *p = hdr + PX_POST_HDR;
        const uint8_t *pend = p + payload_len;
        if (docid >= first && docid <= last) {
            const uint8_t *ep = p;
            const uint8_t *eend = p + entry_len;
            uint32_t gaps[PX_POST_BLOCK];
            uint32_t tfs_tmp[PX_POST_BLOCK];
            uint32_t npos_arr[PX_POST_BLOCK];
            size_t used = unpack_for(ep, eend, n ? n - 1 : 0, gaps);
            if (!used)
                return -1;
            ep += used;
            used = unpack_for(ep, eend, n, tfs_tmp);
            if (!used)
                return -1;
            ep += used;
            used = unpack_for(ep, eend, n, npos_arr);
            if (!used)
                return -1;
            int target = -1;
            uint32_t docv = first;
            if (n && docv == docid)
                target = 0;
            for (uint32_t i2 = 1; i2 < n; i2++) {
                docv += gaps[i2 - 1];
                if (docv == docid)
                    target = (int)i2;
                else if (docv > docid)
                    break;
            }
            if (target < 0)
                return 0;
            uint32_t total_occ = 0;
            for (uint32_t i2 = 0; i2 < n; i2++)
                total_occ += npos_arr[i2];
            uint32_t *seqd = (uint32_t *)malloc(
                (total_occ ? total_occ : 1) * sizeof(uint32_t));
            uint32_t *lined = (uint32_t *)malloc(
                (total_occ ? total_occ : 1) * sizeof(uint32_t));
            if (!seqd || !lined) {
                free(seqd);
                free(lined);
                return -1;
            }
            const uint8_t *op = p + entry_len;
            const uint8_t *oend = pend;
            size_t u1 = unpack_for(op, oend, total_occ, seqd);
            size_t u2 = u1 ? unpack_for(op + u1, oend, total_occ, lined) : 0;
            if (!u1 || !u2) {
                free(seqd);
                free(lined);
                return -1;
            }
            uint32_t base_idx = 0;
            for (int eidx = 0; eidx < target; eidx++)
                base_idx += npos_arr[eidx];
            uint64_t seq = 0, line = 0;
            for (uint32_t x = 0; x < npos_arr[target]; x++) {
                seq += seqd[base_idx + x];
                line += lined[base_idx + x];
                if (seqs_out && *n_out < cap)
                    seqs_out[*n_out] = (uint32_t)seq;
                if (lines_out && *n_out < cap)
                    lines_out[*n_out] = (uint32_t)line;
                (*n_out)++;
            }
            free(seqd);
            free(lined);
            return 1;
        }
        off += PX_POST_HDR + payload_len;
    }
    return 0;
}

int pidx_doc_term_occs(pidx_reader *r, pidx_scratch *s, const char *term,
                       uint32_t docid, uint32_t *seqs, uint32_t *lines,
                       uint32_t cap, uint32_t *n_out) {
    (void)s;
    if (!r || !term || !n_out)
        return PIDX_ERR_ARG;
    *n_out = 0;
    term_meta_t meta;
    if (reader_lookup_term(r, term, (uint32_t)strlen(term), &meta) != 0)
        return PIDX_OK;
    int found = decode_doc_occs(r, &meta, docid, seqs, lines, cap, n_out);
    if (found < 0)
        return PIDX_ERR_FORMAT;
    return PIDX_OK;
}

int pidx_doc_term_lines(pidx_reader *r, pidx_scratch *s, const char *term,
                        uint32_t docid, uint32_t *lines, uint32_t cap,
                        uint32_t *n_out) {
    return pidx_doc_term_occs(r, s, term, docid, NULL, lines, cap, n_out);
}

/* ------------------------------------------------------------ modes */

static int topk_offer(pidx_scratch *s, uint32_t *n_hits, uint32_t k,
                      pidx_hit hit) {
    if (s->hits_cap < k) {
        pidx_hit *nh = (pidx_hit *)realloc(s->hits, k * sizeof *nh);
        if (!nh)
            return -1;
        s->hits = nh;
        s->hits_cap = k;
    }
    if (*n_hits < k) {
        s->hits[(*n_hits)++] = hit;
    } else {
        uint32_t worst_i = 0;
        for (uint32_t x = 1; x < *n_hits; x++)
            if (hit_worse(&s->hits[x], &s->hits[worst_i]))
                worst_i = x;
        if (hit_worse(&s->hits[worst_i], &hit))
            s->hits[worst_i] = hit;
    }
    return 0;
}

static void topk_sort(pidx_scratch *s, uint32_t n_hits) {
    for (uint32_t i = 1; i < n_hits; i++) {
        pidx_hit key = s->hits[i];
        uint32_t j = i;
        while (j > 0 && hit_worse(&s->hits[j - 1], &key)) {
            s->hits[j] = s->hits[j - 1];
            j--;
        }
        s->hits[j] = key;
    }
}

/* First raw token of query, lowercased, into buf. Returns length or 0. */
static uint32_t first_token_lower(const char *query, char *buf) {
    size_t i = 0;
    while (query[i] && !px_is_token_char((unsigned char)query[i]))
        i++;
    uint32_t n = 0;
    while (query[i] && px_is_token_char((unsigned char)query[i])) {
        if (n < PX_TERM_MAX)
            buf[n] = px_lower(query[i]);
        n++;
        i++;
    }
    if (n > PX_TERM_MAX)
        return 0;
    buf[n] = '\0';
    return n;
}

static int search_exact(pidx_reader *r, pidx_scratch *s, const char *query,
                        uint32_t k, pidx_hit *out, uint32_t *n_out) {
    char term[PX_TERM_MAX + 1];
    uint32_t tlen = first_token_lower(query, term);
    *n_out = 0;
    if (tlen < PX_TERM_MIN)
        return PIDX_OK;
    term_meta_t meta;
    if (reader_lookup_term(r, term, tlen, &meta) != 0)
        return PIDX_OK;
    s->metrics.terms_resolved++;
    cursor_t c;
    memset(&c, 0, sizeof c);
    c.block_off = meta.post_off;
    c.post_end = meta.post_off + meta.post_len;
    c.metrics = &s->metrics;
    if (cursor_load_header(r, &c) != 0)
        return PIDX_OK;
    uint32_t n_hits = 0;
    while (c.active) {
        if (cursor_decode(r, &c) != 0)
            break;
        for (uint32_t i = 0; i < c.n; i++) {
            uint32_t docid = c.docs[i];
            if (reader_is_deleted(r, docid))
                continue;
            s->metrics.docs_scored++;
            pidx_hit hit;
            hit.docid = docid;
            hit.score = (float)c.tfs[i];
            if (topk_offer(s, &n_hits, k, hit) != 0)
                return PIDX_ERR_NOMEM;
        }
        cursor_advance_block(r, &c);
    }
    topk_sort(s, n_hits);
    memcpy(out, s->hits, n_hits * sizeof *out);
    *n_out = n_hits;
    return PIDX_OK;
}

#define PX_PHRASE_MAX_TERMS 16u
#define PX_PHRASE_OCC_CAP 4096u

static int search_phrase(pidx_reader *r, pidx_scratch *s, const char *query,
                         uint32_t k, pidx_hit *out, uint32_t *n_out) {
    *n_out = 0;
    /* raw tokens, full lowercase forms */
    char terms[PX_PHRASE_MAX_TERMS][PX_TERM_MAX + 1];
    uint32_t n_terms = 0;
    size_t i = 0;
    while (query[i] && n_terms < PX_PHRASE_MAX_TERMS) {
        if (!px_is_token_char((unsigned char)query[i])) {
            i++;
            continue;
        }
        uint32_t n = 0;
        while (query[i] && px_is_token_char((unsigned char)query[i])) {
            if (n < PX_TERM_MAX)
                terms[n_terms][n] = px_lower(query[i]);
            n++;
            i++;
        }
        if (n >= PX_TERM_MIN && n <= PX_TERM_MAX) {
            terms[n_terms][n] = '\0';
            n_terms++;
        }
    }
    if (n_terms == 0)
        return PIDX_OK;
    if (n_terms == 1)
        return search_exact(r, s, query, k, out, n_out);

    term_meta_t metas[PX_PHRASE_MAX_TERMS];
    for (uint32_t t = 0; t < n_terms; t++) {
        if (reader_lookup_term(r, terms[t], (uint32_t)strlen(terms[t]),
                               &metas[t]) != 0)
            return PIDX_OK;
        s->metrics.terms_resolved++;
    }
    /* occurrence seq buffers per term */
    uint32_t *occ = (uint32_t *)malloc((size_t)n_terms * PX_PHRASE_OCC_CAP *
                                       sizeof(uint32_t));
    if (!occ)
        return PIDX_ERR_NOMEM;
    uint32_t counts[PX_PHRASE_MAX_TERMS];
    uint32_t n_hits = 0;
    int rc = PIDX_OK;
    cursor_t c;
    memset(&c, 0, sizeof c);
    c.block_off = metas[0].post_off;
    c.post_end = metas[0].post_off + metas[0].post_len;
    c.metrics = &s->metrics;
    if (cursor_load_header(r, &c) != 0) {
        free(occ);
        return PIDX_OK;
    }
    while (c.active && rc == PIDX_OK) {
        if (cursor_decode(r, &c) != 0)
            break;
        for (uint32_t pi = 0; pi < c.n; pi++) {
            uint32_t docid = c.docs[pi];
            if (reader_is_deleted(r, docid))
                continue;
            s->metrics.docs_scored++;
            int all_found = 1;
            for (uint32_t t = 1; t < n_terms; t++) {
                uint32_t nn = 0;
                int f = decode_doc_occs(r, &metas[t], docid,
                                        occ + (size_t)t * PX_PHRASE_OCC_CAP,
                                        NULL, PX_PHRASE_OCC_CAP, &nn);
                counts[t] = nn;
                if (f <= 0 || nn == 0) {
                    all_found = 0;
                    break;
                }
            }
            if (!all_found)
                continue;
            /* seqs of term0 from its own posting in this block */
            uint32_t n0 = 0;
            int f0 = decode_doc_occs(r, &metas[0], docid, occ, NULL,
                                     PX_PHRASE_OCC_CAP, &n0);
            if (f0 <= 0)
                continue;
            counts[0] = n0;
            uint32_t occurrences = 0;
            uint32_t ptrs[PX_PHRASE_MAX_TERMS];
            memset(ptrs, 0, sizeof ptrs);
            for (uint32_t a = 0; a < counts[0]; a++) {
                uint32_t base_seq = occ[a];
                int chain = 1;
                for (uint32_t t = 1; t < n_terms; t++) {
                    uint32_t want = base_seq + t;
                    const uint32_t *list =
                        occ + (size_t)t * PX_PHRASE_OCC_CAP;
                    while (ptrs[t] < counts[t] && list[ptrs[t]] < want)
                        ptrs[t]++;
                    if (ptrs[t] >= counts[t] || list[ptrs[t]] != want) {
                        chain = 0;
                        break;
                    }
                }
                if (chain)
                    occurrences++;
            }
            if (occurrences) {
                pidx_hit hit;
                hit.docid = docid;
                hit.score = (float)occurrences;
                if (topk_offer(s, &n_hits, k, hit) != 0) {
                    rc = PIDX_ERR_NOMEM;
                    break;
                }
            }
        }
        cursor_advance_block(r, &c);
    }
    free(occ);
    if (rc != PIDX_OK)
        return rc;
    topk_sort(s, n_hits);
    memcpy(out, s->hits, n_hits * sizeof *out);
    *n_out = n_hits;
    return PIDX_OK;
}

int pidx_search_mode(pidx_reader *r, pidx_scratch *s, const char *query,
                     int mode, uint32_t k, pidx_hit *out, uint32_t *n_out) {
    if (!r || !s || !query || !out || !n_out || k == 0)
        return PIDX_ERR_ARG;
    *n_out = 0;
    pidx_scratch_reset_metrics(s);
    if (mode == PIDX_MODE_RANKED)
        return pidx_search(r, s, query, k, out, n_out);
    if (r->doc_count == 0 || r->term_count == 0)
        return PIDX_OK;
    if (mode == PIDX_MODE_EXACT)
        return search_exact(r, s, query, k, out, n_out);
    if (mode == PIDX_MODE_PHRASE)
        return search_phrase(r, s, query, k, out, n_out);
    return PIDX_ERR_ARG;
}


/* ------------------------------------------------------------ merging */
/*
 * Segment merge: k-way merge of sorted term lists. Segments partition
 * the global docid range (docid_base..docid_base+n_docs), so a term's
 * postings concatenate in docid order; block boundaries and score
 * bounds are recomputed against merged corpus statistics.
 */

typedef struct {
    pidx_reader *r;
    uint32_t blk, x;
    int done;
    char term[PX_TERM_MAX + 1];
    uint32_t term_len;
    term_meta_t meta;
} term_iter_t;

static int term_iter_advance(term_iter_t *it) {
    if (it->done)
        return 0;
    for (;;) {
        if (it->blk >= it->r->n_blocks) {
            it->done = 1;
            return 0;
        }
        uint32_t tlen = 0;
        term_meta_t m;
        if (decode_term_block_entry(it->r, it->r->block_offs[it->blk], it->x,
                                    it->term, &tlen, &m) != 0) {
            it->blk++;
            it->x = 0;
            continue;
        }
        it->term_len = tlen;
        it->meta = m;
        it->meta.ordinal = it->blk * PX_TERM_BLOCK + it->x;
        it->x++;
        return 1;
    }
}

typedef struct {
    char term[PX_TERM_MAX + 1];
    uint32_t len;
    uint64_t df;
    uint64_t post_off, post_len;
} merged_term_t;

typedef struct {
    px_writer_t *w;
    const uint32_t *doc_lens; /* final corpus, indexed by global docid */
    double *doc_k;            /* per-doc BM25 K, built once per merge */
    double avg_len;
    int err;
    const uint8_t *deleted_bits; /* global tombstone bitmap or NULL */
    uint64_t deleted_bytes;
    /* current output block accumulator */
    uint32_t docs[PX_POST_BLOCK];
    uint32_t tfs[PX_POST_BLOCK];
    uint32_t line_off[PX_POST_BLOCK];
    uint32_t line_n[PX_POST_BLOCK];
    uint32_t *lines; /* PX_POST_BLOCK*PX_MAX_POS */
    uint32_t *seqs;
    uint32_t n_lines_total;
    uint32_t n;
    /* per-term impact head (top-64 by tf-norm), maintained during
     * feed and flushed to IMPC at term end */
    float imp_norm[64];
    uint32_t imp_doc[64];
    uint32_t imp_tf[64];
    uint32_t imp_n;
} merge_ctx_t;

static int ctx_is_deleted(const merge_ctx_t *ctx, uint32_t docid) {
    if (!ctx->deleted_bits)
        return 0;
    uint64_t bi = docid / 8;
    if (bi >= ctx->deleted_bytes)
        return 0;
    return (ctx->deleted_bits[bi] >> (docid % 8)) & 1u;
}

static int merge_flush_block(merge_ctx_t *ctx) {
    if (ctx->n == 0 || ctx->err)
        return ctx->err ? -1 : 0;
    float block_max_norm = 0.0f;
    uint32_t block_max_tf = 0;
    for (uint32_t i = 0; i < ctx->n; i++) {
        double f = (double)ctx->tfs[i];
        double norm = (f * 2.2) / (f + ctx->doc_k[ctx->docs[i]]);
        if ((float)norm > block_max_norm)
            block_max_norm = (float)norm;
        if (ctx->tfs[i] > block_max_tf)
            block_max_tf = ctx->tfs[i];
    }
    px_buf_t block = {0};
    px_buf_t occbuf = {0};
    {
        uint32_t gaps[PX_POST_BLOCK];
        uint32_t noccs[PX_POST_BLOCK];
        uint32_t *seqd = ctx->seqs;
        uint32_t *lined = ctx->lines;
        for (uint32_t i = 1; i < ctx->n; i++)
            gaps[i - 1] = ctx->docs[i] - ctx->docs[i - 1];
        for (uint32_t i = 0; i < ctx->n; i++)
            noccs[i] = ctx->line_n[i];
        /* accumulator holds absolute seq/line; convert in place to
         * per-posting deltas (accumulator resets after flush). */
        for (uint32_t i = 0; i < ctx->n; i++) {
            uint32_t prev_line = 0, prev_seq = 0;
            for (uint32_t li = 0; li < ctx->line_n[i]; li++) {
                uint32_t idx = ctx->line_off[i] + li;
                uint32_t seq = seqd[idx], line = lined[idx];
                seqd[idx] = seq - prev_seq;
                prev_seq = seq;
                lined[idx] = line - prev_line;
                prev_line = line;
            }
        }
        if (pack_for(gaps, ctx->n ? ctx->n - 1 : 0, &block) != 0 ||
            pack_for(ctx->tfs, ctx->n, &block) != 0 ||
            pack_for(noccs, ctx->n, &block) != 0 ||
            pack_for(seqd, ctx->n_lines_total, &occbuf) != 0 ||
            pack_for(lined, ctx->n_lines_total, &occbuf) != 0)
            ctx->err = 1;
    }
    if (!ctx->err) {
        uint8_t hdr[PX_POST_HDR];
        uint32_t norm_bits;
        memcpy(&norm_bits, &block_max_norm, 4);
        px_put_u32le(hdr + 0, block_max_tf);
        px_put_u32le(hdr + 4, norm_bits);
        px_put_u32le(hdr + 8, ctx->n);
        px_put_u32le(hdr + 12, (uint32_t)block.len);
        px_put_u32le(hdr + 16, (uint32_t)occbuf.len);
        px_put_u32le(hdr + 20, ctx->docs[0]);
        px_put_u32le(hdr + 24, ctx->docs[ctx->n - 1]);
        if (px_writer_write(ctx->w, hdr, sizeof hdr) != 0 ||
            px_writer_write(ctx->w, block.data, block.len) != 0 ||
            px_writer_write(ctx->w, occbuf.data, occbuf.len) != 0)
            ctx->err = 1;
    }
    px_buf_free(&block);
    px_buf_free(&occbuf);
    ctx->n = 0;
    ctx->n_lines_total = 0;
    return ctx->err ? -1 : 0;
}

static int merge_add_posting(merge_ctx_t *ctx, uint32_t docid, uint32_t tf,
                             const uint32_t *seqs, const uint32_t *lines,
                             uint32_t n_lines) {
    if (ctx_is_deleted(ctx, docid))
        return 0; /* compacted away */
    {
        double f = (double)tf;
        double norm = (f * 2.2) / (f + ctx->doc_k[docid]);
        float nf = (float)norm;
        uint32_t pos = 0;
        while (pos < ctx->imp_n &&
               (ctx->imp_norm[pos] > nf ||
                (ctx->imp_norm[pos] == nf && ctx->imp_doc[pos] < docid)))
            pos++;
        if (pos < 64) {
            uint32_t top = ctx->imp_n < 64 ? ctx->imp_n : 63;
            for (uint32_t y = top; y > pos; y--) {
                ctx->imp_norm[y] = ctx->imp_norm[y - 1];
                ctx->imp_doc[y] = ctx->imp_doc[y - 1];
                ctx->imp_tf[y] = ctx->imp_tf[y - 1];
            }
            ctx->imp_norm[pos] = nf;
            ctx->imp_doc[pos] = docid;
            ctx->imp_tf[pos] = tf;
            if (ctx->imp_n < 64)
                ctx->imp_n++;
        }
    }
    if (ctx->n == PX_POST_BLOCK && merge_flush_block(ctx) != 0)
        return -1;
    uint32_t i = ctx->n++;
    ctx->docs[i] = docid;
    ctx->tfs[i] = tf;
    ctx->line_off[i] = ctx->n_lines_total;
    ctx->line_n[i] = n_lines;
    if (n_lines) {
        memcpy(ctx->lines + ctx->n_lines_total, lines,
               n_lines * sizeof(uint32_t));
        memcpy(ctx->seqs + ctx->n_lines_total, seqs,
               n_lines * sizeof(uint32_t));
        ctx->n_lines_total += n_lines;
    }
    return 0;
}

/* Stream one segment term's postings into the merge accumulator. */
static int merge_feed_term(merge_ctx_t *ctx, pidx_reader *r,
                           const term_meta_t *meta) {
    uint64_t off = meta->post_off;
    uint64_t end = meta->post_off + meta->post_len;
    uint32_t lines_tmp[PX_MAX_POS];
    uint32_t seqs_tmp[PX_MAX_POS];
    while (off + PX_POST_HDR <= end) {
        const uint8_t *hdr = r->base + off;
        uint32_t n = px_get_u32le(hdr + 8);
        uint32_t entry_len = px_get_u32le(hdr + 12);
        uint32_t occ_len = px_get_u32le(hdr + 16);
        uint32_t first = px_get_u32le(hdr + 20);
        uint32_t payload_len = entry_len + occ_len;
        const uint8_t *ep = hdr + PX_POST_HDR;
        const uint8_t *eend = ep + entry_len;
        uint32_t gaps[PX_POST_BLOCK];
        uint32_t tfs4[PX_POST_BLOCK];
        uint32_t noccs4[PX_POST_BLOCK];
        size_t used = unpack_for(ep, eend, n ? n - 1 : 0, gaps);
        if (!used)
            return -1;
        ep += used;
        used = unpack_for(ep, eend, n, tfs4);
        if (!used)
            return -1;
        ep += used;
        used = unpack_for(ep, eend, n, noccs4);
        if (!used)
            return -1;
        ep += used;
        uint32_t total_occ = 0;
        for (uint32_t i2 = 0; i2 < n; i2++)
            total_occ += noccs4[i2];
        uint32_t *seqd = (uint32_t *)malloc(
            (total_occ ? total_occ : 1) * sizeof(uint32_t));
        uint32_t *lined = (uint32_t *)malloc(
            (total_occ ? total_occ : 1) * sizeof(uint32_t));
        if (!seqd || !lined) {
            free(seqd);
            free(lined);
            return -1;
        }
        const uint8_t *op = ep;
        const uint8_t *oend = op + occ_len;
        size_t u1 = unpack_for(op, oend, total_occ, seqd);
        size_t u2 = u1 ? unpack_for(op + u1, oend, total_occ, lined) : 0;
        if (!u1 || !u2) {
            free(seqd);
            free(lined);
            return -1;
        }
        uint32_t docv = first;
        uint32_t base_idx = 0;
        int bad = 0;
        for (uint32_t i2 = 0; i2 < n && !bad; i2++) {
            if (i2 > 0)
                docv += gaps[i2 - 1];
            uint64_t seq = 0, line = 0;
            uint32_t kept = 0;
            for (uint32_t x = 0; x < noccs4[i2]; x++) {
                seq += seqd[base_idx + x];
                line += lined[base_idx + x];
                if (kept < PX_OCC_STORE_CAP) {
                    seqs_tmp[kept] = (uint32_t)seq;
                    lines_tmp[kept] = (uint32_t)line;
                    kept++;
                }
            }
            base_idx += noccs4[i2];
            if (merge_add_posting(ctx, docv, tfs4[i2], seqs_tmp, lines_tmp,
                                  kept) != 0)
                bad = 1;
        }
        free(seqd);
        free(lined);
        if (bad)
            return -1;
        off += PX_POST_HDR + payload_len;
    }
    return 0;
}

int pidx_merge2(const char *const *segment_paths, uint32_t n_segments,
                const char *tombstone_path, const char *out_path) {
    if (!segment_paths || !out_path || n_segments == 0)
        return PIDX_ERR_ARG;
    int rc = PIDX_ERR_IO;
    pidx_reader **readers = (pidx_reader **)calloc(n_segments, sizeof *readers);
    uint32_t *order = (uint32_t *)malloc(n_segments * sizeof(uint32_t));
    uint64_t *str_base = (uint64_t *)calloc(n_segments, sizeof(uint64_t));
    uint32_t *doc_lens = NULL;
    merged_term_t *mterms = NULL;
    uint32_t n_mterms = 0, cap_mterms = 0;
    term_iter_t *iters = NULL;
    px_writer_t w;
    int w_live = 0;
    merge_ctx_t ctx;
    memset(&ctx, 0, sizeof ctx);
    if (!readers || !order || !str_base)
        goto done;

    for (uint32_t i = 0; i < n_segments; i++) {
        int err = 0;
        readers[i] = pidx_open(segment_paths[i], 0, &err);
        if (!readers[i])
            goto done;
        order[i] = i;
    }
    /* sort segment indices by docid_base (insertion sort, n small) */
    for (uint32_t i = 1; i < n_segments; i++) {
        uint32_t key = order[i];
        uint32_t j = i;
        while (j > 0 && pidx_docid_base(readers[order[j - 1]]) >
                            pidx_docid_base(readers[key])) {
            order[j] = order[j - 1];
            j--;
        }
        order[j] = key;
    }
    uint64_t total_docs = 0, total_tokens = 0;
    {
        uint64_t expect = 0;
        for (uint32_t oi = 0; oi < n_segments; oi++) {
            pidx_reader *r = readers[order[oi]];
            if (pidx_docid_base(r) != expect)
                goto done; /* gap or overlap in docid ranges */
            expect += r->doc_count;
            total_docs += r->doc_count;
            total_tokens += r->total_tokens;
        }
    }
    doc_lens = (uint32_t *)calloc(total_docs ? total_docs : 1, sizeof(uint32_t));
    if (!doc_lens)
        goto done;
    for (uint32_t oi = 0; oi < n_segments; oi++) {
        pidx_reader *r = readers[order[oi]];
        const px_section_t *docs_sec = reader_section(r, "DOCS");
        if (!docs_sec)
            goto done;
        uint64_t base = pidx_docid_base(r);
        for (uint64_t d = 0; d < r->doc_count; d++) {
            const uint8_t *ent = r->base + docs_sec->offset +
                                 d * PX_DOC_ENTRY;
            doc_lens[base + d] = px_get_u32le(ent + 8);
        }
    }
    ctx.doc_lens = doc_lens;
    ctx.avg_len = total_docs ? (double)total_tokens / (double)total_docs : 0.0;
    ctx.doc_k = (double *)malloc((total_docs ? total_docs : 1) * sizeof(double));
    if (!ctx.doc_k)
        goto done;
    for (uint64_t d = 0; d < total_docs; d++) {
        double dl = doc_lens[d] ? (double)doc_lens[d] : 1.0;
        double av = ctx.avg_len > 0.0 ? ctx.avg_len : 1.0;
        ctx.doc_k[d] = 1.2 * (0.25 + 0.75 * dl / av);
    }
    ctx.lines = (uint32_t *)malloc((size_t)PX_POST_BLOCK * PX_MAX_POS *
                                   sizeof(uint32_t));
    ctx.seqs = (uint32_t *)malloc((size_t)PX_POST_BLOCK * PX_MAX_POS *
                                  sizeof(uint32_t));
    if (!ctx.lines || !ctx.seqs)
        goto done;
    /* global tombstone bitmap: segment DELE sections (rebased) union
     * the optional external tombstone file, in global docid space */
    {
        uint64_t nbytes = (total_docs + 7) / 8;
        uint8_t *bits = (uint8_t *)calloc(nbytes ? nbytes : 1, 1);
        if (!bits)
            goto done;
        for (uint32_t oi = 0; oi < n_segments; oi++) {
            pidx_reader *r = readers[order[oi]];
            const px_section_t *dele_sec = reader_section(r, "DELE");
            if (!dele_sec)
                continue;
            uint64_t base = pidx_docid_base(r);
            for (uint64_t d = 0; d < r->doc_count; d++) {
                uint64_t g = base + d;
                if (dele_sec->len > d / 8 &&
                    ((r->base[dele_sec->offset + d / 8] >> (d % 8)) & 1u)) {
                    bits[g / 8] = (uint8_t)(bits[g / 8] | (1u << (g % 8)));
                }
            }
        }
        if (tombstone_path) {
            FILE *tf = fopen(tombstone_path, "rb");
            if (!tf)
                goto done_free_bits;
            uint8_t buf[8192];
            size_t got;
            uint64_t pos = 0;
            while ((got = fread(buf, 1, sizeof buf, tf)) > 0) {
                for (size_t i = 0; i < got && pos + i < nbytes; i++)
                    bits[pos + i] = (uint8_t)(bits[pos + i] | buf[i]);
                pos += got;
            }
            fclose(tf);
        }
        ctx.deleted_bits = bits;
        ctx.deleted_bytes = nbytes;
        goto after_bits;
    done_free_bits:
        free(bits);
        goto done;
    after_bits:;
    }
    if (px_writer_init(&w, out_path) != 0)
        goto done;
    w_live = 1;
    ctx.w = &w;

    px_section_t secs[5];
    uint32_t n_secs = 0;
    px_buf_t impbuf = {0};
    /* STRN: concatenate, record per-segment string bases */
    if (px_writer_align8(&w) != 0)
        goto done;
    secs[n_secs].offset = px_writer_tell(&w);
    memcpy(secs[n_secs].fourcc, "STRN", 4);
    for (uint32_t oi = 0; oi < n_segments; oi++) {
        pidx_reader *r = readers[order[oi]];
        const px_section_t *strn = reader_section(r, "STRN");
        if (!strn)
            goto done;
        str_base[oi] = px_writer_tell(&w) - secs[n_secs].offset;
        if (px_writer_write(&w, r->base + strn->offset, (size_t)strn->len) != 0)
            goto done;
    }
    secs[n_secs].len = px_writer_tell(&w) - secs[n_secs].offset;
    n_secs++;
    /* DOCS: rebased offsets */
    if (px_writer_align8(&w) != 0)
        goto done;
    secs[n_secs].offset = px_writer_tell(&w);
    memcpy(secs[n_secs].fourcc, "DOCS", 4);
    secs[n_secs].len = total_docs * PX_DOC_ENTRY;
    for (uint32_t oi = 0; oi < n_segments; oi++) {
        pidx_reader *r = readers[order[oi]];
        const px_section_t *docs_sec = reader_section(r, "DOCS");
        if (!docs_sec)
            goto done;
        for (uint64_t d = 0; d < r->doc_count; d++) {
            const uint8_t *ent = r->base + docs_sec->offset +
                                 d * PX_DOC_ENTRY;
            uint8_t out_ent[PX_DOC_ENTRY];
            px_put_u32le(out_ent + 0,
                         px_get_u32le(ent + 0) + (uint32_t)str_base[oi]);
            px_put_u32le(out_ent + 4, px_get_u32le(ent + 4));
            px_put_u32le(out_ent + 8, px_get_u32le(ent + 8));
            px_put_u32le(out_ent + 12,
                         px_get_u32le(ent + 12) + (uint32_t)str_base[oi]);
            px_put_u32le(out_ent + 16, px_get_u32le(ent + 16));
            if (px_writer_write(&w, out_ent, sizeof out_ent) != 0)
                goto done;
        }
    }
    n_secs++;
    /* POST + TERM via k-way merge */
    if (px_writer_align8(&w) != 0)
        goto done;
    secs[n_secs].offset = px_writer_tell(&w);
    memcpy(secs[n_secs].fourcc, "POST", 4);
    uint64_t post_start = px_writer_tell(&w);
    iters = (term_iter_t *)calloc(n_segments, sizeof(term_iter_t));
    if (!iters)
        goto done;
    for (uint32_t oi = 0; oi < n_segments; oi++) {
        iters[oi].r = readers[order[oi]];
        if (ensure_term_index(iters[oi].r) != 0)
            goto done;
        term_iter_advance(&iters[oi]);
    }
    for (;;) {
        /* find minimum current term */
        int best = -1;
        for (uint32_t oi = 0; oi < n_segments; oi++) {
            if (iters[oi].done)
                continue;
            if (best < 0 ||
                term_cmp_slice(iters[oi].term, iters[oi].term_len,
                               iters[best].term, iters[best].term_len) < 0)
                best = (int)oi;
        }
        if (best < 0)
            break;
        char bterm[PX_TERM_MAX + 1];
        uint32_t blen = iters[best].term_len;
        memcpy(bterm, iters[best].term, blen);
        bterm[blen] = '\0';
        if (n_mterms == cap_mterms) {
            uint32_t ncap = cap_mterms ? cap_mterms * 2 : 1024;
            merged_term_t *np =
                (merged_term_t *)realloc(mterms, ncap * sizeof *np);
            if (!np)
                goto done;
            mterms = np;
            cap_mterms = ncap;
        }
        merged_term_t *mt = &mterms[n_mterms++];
        memset(mt, 0, sizeof *mt);
        memcpy(mt->term, bterm, blen);
        mt->term[blen] = '\0';
        mt->len = blen;
        mt->post_off = px_writer_tell(&w);
        ctx.n = 0;
        ctx.n_lines_total = 0;
        ctx.imp_n = 0;
        /* all segments carrying this term, in docid order */
        for (uint32_t oi = 0; oi < n_segments; oi++) {
            if (iters[oi].done)
                continue;
            if (iters[oi].term_len == blen &&
                memcmp(iters[oi].term, bterm, blen) == 0) {
                mt->df += iters[oi].meta.df;
                if (merge_feed_term(&ctx, iters[oi].r, &iters[oi].meta) != 0)
                    goto done;
                term_iter_advance(&iters[oi]);
            }
        }
        if (merge_flush_block(&ctx) != 0)
            goto done;
        mt->post_len = px_writer_tell(&w) - mt->post_off;
        {
            uint8_t chdr[4];
            px_put_u32le(chdr, ctx.imp_n);
            if (px_buf_push(&impbuf, chdr, 4) != 0)
                goto done;
            for (uint32_t x = 0; x < ctx.imp_n; x++) {
                uint8_t ent[8];
                px_put_u32le(ent, ctx.imp_doc[x]);
                px_put_u32le(ent + 4, ctx.imp_tf[x]);
                if (px_buf_push(&impbuf, ent, 8) != 0)
                    goto done;
            }
        }
    }
    secs[n_secs].len = px_writer_tell(&w) - post_start;
    n_secs++;
    if (px_writer_align8(&w) != 0)
        goto done;
    secs[n_secs].offset = px_writer_tell(&w);
    memcpy(secs[n_secs].fourcc, "IMPC", 4);
    secs[n_secs].len = impbuf.len;
    if (px_writer_write(&w, impbuf.data, impbuf.len) != 0)
        goto done;
    n_secs++;
    /* TERM */
    if (px_writer_align8(&w) != 0)
        goto done;
    secs[n_secs].offset = px_writer_tell(&w);
    memcpy(secs[n_secs].fourcc, "TERM", 4);
    uint64_t term_start = px_writer_tell(&w);
    for (uint32_t base = 0; base < n_mterms; base += PX_TERM_BLOCK) {
        uint32_t chunk = n_mterms - base;
        if (chunk > PX_TERM_BLOCK)
            chunk = PX_TERM_BLOCK;
        merged_term_t *first = &mterms[base];
        uint8_t lh[4];
        px_put_u32le(lh, first->len);
        if (px_writer_write(&w, lh, 4) != 0 ||
            px_writer_write(&w, first->term, first->len) != 0)
            goto done;
        px_put_u32le(lh, chunk);
        if (px_writer_write(&w, lh, 4) != 0)
            goto done;
        const char *prev = first->term;
        uint32_t prev_len = first->len;
        for (uint32_t x = 0; x < chunk; x++) {
            merged_term_t *mt = &mterms[base + x];
            uint32_t limit = prev_len < mt->len ? prev_len : mt->len;
            uint32_t shared = 0;
            while (shared < limit && prev[shared] == mt->term[shared])
                shared++;
            uint8_t eh[2];
            eh[0] = (uint8_t)shared;
            eh[1] = (uint8_t)(mt->len - shared);
            uint8_t fx[12];
            px_put_u32le(fx + 0, (uint32_t)mt->df);
            px_put_u32le(fx + 4, (uint32_t)mt->post_off);
            px_put_u32le(fx + 8, (uint32_t)mt->post_len);
            if (px_writer_write(&w, eh, 2) != 0 ||
                px_writer_write(&w, mt->term + shared, mt->len - shared) != 0 ||
                px_writer_write(&w, fx, 12) != 0)
                goto done;
            prev = mt->term;
            prev_len = mt->len;
        }
    }
    secs[n_secs].len = px_writer_tell(&w) - term_start;
    n_secs++;
    if (px_writer_align8(&w) != 0)
        goto done;
    {
        px_header_t hdr;
        memset(&hdr, 0, sizeof hdr);
        memcpy(hdr.magic, PX_MAGIC, 4);
        hdr.version = PX_VERSION;
        hdr.flags = 0;
        hdr.section_count = (uint16_t)n_secs;
        hdr.header_len = PX_HEADER_LEN;
        hdr.field_a = total_docs;
        hdr.field_b = n_mterms;
        hdr.field_c = total_tokens;
        if (px_writer_finish(&w, &hdr, secs, n_secs) == 0)
            rc = PIDX_OK;
        w_live = 0;
    }

done:
    if (w_live && w.fp)
        fclose(w.fp);
    free(ctx.doc_k);
    free((void *)ctx.deleted_bits);
    free(ctx.seqs);
    free(ctx.lines);
    px_buf_free(&impbuf);
    free(iters);
    free(mterms);
    free(doc_lens);
    free(str_base);
    free(order);
    if (readers) {
        for (uint32_t i = 0; i < n_segments; i++)
            if (readers[i])
                pidx_close(readers[i]);
        free(readers);
    }
    return rc;
}


int pidx_merge(const char *const *segment_paths, uint32_t n_segments,
               const char *out_path) {
    return pidx_merge2(segment_paths, n_segments, NULL, out_path);
}
