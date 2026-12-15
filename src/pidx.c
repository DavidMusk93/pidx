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
#define PX_VERSION 8u /* v8: compact FOR stream headers (varint min, u8 width, varint exceptions) */
#define PX_TERM_BLOCK 32u
/* Restart interval for the front-coded term dictionary: every R-th
 * entry stores a full key and the block carries a u16 offset table, so
 * a lookup decodes at most R entries instead of up to 32. The table is
 * 2 * 32/R bytes per block — same page as the block. */
#define PX_TERM_RESTART 8u
#define PX_POST_BLOCK 64u
#define PX_INLINE_MAX 16u      /* df<=16 terms store raw postings inline */
#define PX_DF_INLINE 0x80000000u /* df bit 31: inline postings */
/* v7 block header: first_doc, last_doc, max_norm, entry_len (u16), occ_len
 * (u16). The postings-per-block count is derived from the term's df and the
 * block index (every block holds PX_POST_BLOCK except the last), and the
 * stored max tf had no reader, so both left the header. 28 -> 16 bytes, which
 * was 32 % of the POST section. */
#define PX_POST_HDR 16u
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
            uint64_t cost = 4 + ((uint64_t)n * w + 7) / 8 +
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
        uint64_t worst = 16 + ((uint64_t)n * width + 7) / 8 +
                         (uint64_t)n * 10 + 8;
        if (worst > (uint64_t)(SIZE_MAX / 2))
            return -1;
        if (px_buf_reserve(out, out->len + (size_t)worst) != 0)
            return -1;
    }
    uint8_t *wp = out->data + out->len;
    uint8_t *const wp_start = wp;
    /* v8 header: varint min, u8 width -- 2-3 bytes instead of 5, counted
     * three times per block (gaps, tfs, occurrences). */
    wp += px_varint_put(wp, mn);
    *wp++ = width;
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
    wp += px_varint_put(wp, n_exc);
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
    uint64_t mn64 = 0;
    size_t mn_used = px_varint_get(p, end, &mn64);
    if (!mn_used || p + mn_used + 1 > end)
        return 0;
    uint32_t mn = (uint32_t)mn64;
    uint8_t width = p[mn_used];
    const uint8_t *q = p + mn_used + 1;
    if (width > 32 || (uint64_t)(end - q) < for_packed_len(n, width))
        return 0;
    if (width == 0) {
        for (uint32_t i = 0; i < n; i++)
            out[i] = mn;
    } else if (width <= 8) {
        /* Eight values of a width <= 8 fit exactly in `width` bytes, so one
         * 64-bit load yields eight values with no accumulator refill. The
         * width-specific bodies make each shift a compile-time constant, so
         * the extraction is straight-line code instead of a loop carrying an
         * accumulator and a count. Widths 1-4 carry most tf streams, 3-8 most
         * gap streams (see `make for-widths`). */
        const uint8_t *cur = q;
        uint64_t mask = (1ULL << width) - 1ULL;
        uint32_t i = 0;
#define UNPACK8(W, M)                                                          \
    for (; i + 8 <= n && (size_t)(end - cur) >= 8; i += 8, cur += (W)) {        \
        uint64_t w;                                                            \
        memcpy(&w, cur, 8);                                                     \
        out[i + 0] = mn + (uint32_t)((w >> (0 * (W))) & (M));                   \
        out[i + 1] = mn + (uint32_t)((w >> (1 * (W))) & (M));                   \
        out[i + 2] = mn + (uint32_t)((w >> (2 * (W))) & (M));                   \
        out[i + 3] = mn + (uint32_t)((w >> (3 * (W))) & (M));                   \
        out[i + 4] = mn + (uint32_t)((w >> (4 * (W))) & (M));                   \
        out[i + 5] = mn + (uint32_t)((w >> (5 * (W))) & (M));                   \
        out[i + 6] = mn + (uint32_t)((w >> (6 * (W))) & (M));                   \
        out[i + 7] = mn + (uint32_t)((w >> (7 * (W))) & (M));                   \
    }
        switch (width) {
        case 1: UNPACK8(1, mask); break;
        case 2: UNPACK8(2, mask); break;
        case 3: UNPACK8(3, mask); break;
        case 4: UNPACK8(4, mask); break;
        case 5: UNPACK8(5, mask); break;
        case 6: UNPACK8(6, mask); break;
        case 7: UNPACK8(7, mask); break;
        default: UNPACK8(8, mask); break;
        }
#undef UNPACK8
        {
            uint64_t acc = 0;
            int accbits = 0;
            for (; i < n; i++) {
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
    uint64_t n_exc64 = 0;
    size_t exc_used = px_varint_get(q, end, &n_exc64);
    if (!exc_used)
        return 0;
    q += exc_used;
    uint32_t n_exc = (uint32_t)n_exc64;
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

/* -------------------------------------------------------------- builder */

typedef struct {
    uint32_t docid;
    uint32_t tf;
    uint32_t n_lines;
    uint32_t occ_off; /* byte offset into b->small_arena: lines then seqs */
} bposting_t;

/* One 64-posting block under assembly: raw entries plus their occurrence
 * pairs. Deltas and bit-packing happen exactly once, when the block closes,
 * so no per-posting structure survives a full block. */
typedef struct {
    uint32_t docs[PX_POST_BLOCK];
    uint32_t tfs[PX_POST_BLOCK];
    /* noccs[i] = occ_off[i + 1] - occ_off[i] (and occ_n - occ_off[n-1] for
     * the last posting), so the accumulator stores no count array. */
    uint32_t occ_off[PX_POST_BLOCK + 1];
    /* Occurrence pairs grow on demand: most postings hold one occurrence,
     * so reserving PX_POST_BLOCK * PX_OCC_STORE_CAP for every live term
     * would cost 8 KiB per term -- which dominates on a real corpus with
     * 10^5 distinct identifiers. */
    uint32_t *seqs;
    uint32_t *lines;
    uint32_t occ_cap;
    uint32_t n;
    uint32_t occ_n;
} bblk_t;

/* Per-term block buffers: only terms that stream blocks allocate one, and
 * they live in one side array so the hash-table entry stays small. The entry
 * size is what a dictionary-heavy corpus pays for -- 262k slots at 48 bytes
 * instead of 104. */
typedef struct {
    px_buf_t posts;
    px_buf_t occs;
} bterm_bufs_t;

typedef struct {
    char *term; /* stable chunk of b->str_pool */
    uint32_t len;
    uint64_t hash;
    uint32_t df;
    /* Terms below the inline threshold keep raw postings: the inline stream
     * is a different encoding and needs the whole list. Slots live in
     * b->small_arena, indexed by offset. */
    uint32_t small_idx;
    uint32_t small_cap;
    uint32_t bufs_idx; /* into b->term_bufs, UINT32_MAX when unused */
    bblk_t *blk;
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
    /* Shared pools: chunked (never-moving) term strings, one arena for the
     * small posting slots, one side array for per-term block buffers. */
    struct str_chunk {
        struct str_chunk *next;
        size_t used, cap;
        char data[];
    } *str_chunk;
    px_buf_t small_arena;
    bterm_bufs_t *term_bufs;
    uint32_t n_term_bufs, cap_term_bufs;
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
    /* LIDX: per-doc line-start table, encoded as (seq_delta, line_delta)
     * varint pairs. Lines are a function of the token sequence plus these
     * transitions, so postings no longer store them (v6). */
    px_buf_t lidx;
    uint64_t *lidx_off;
    uint32_t lidx_off_cap;
    double *k_scratch; /* per-doc BM25 K table, built at finish */
    uint32_t k_cap;
};

/* Reserve room for `extra` more bytes in the term-slot arena, growing
 * geometrically: px_buf_reserve's 1.25x steps would copy the whole arena
 * tens of times on a multi-MB build. */
static int bt_arena_reserve(pidx_builder *b, size_t extra) {
    size_t need = b->small_arena.len + extra;
    if (need <= b->small_arena.cap)
        return 0;
    size_t cap = b->small_arena.cap ? b->small_arena.cap * 2 : (1u << 16);
    while (cap < need)
        cap *= 2;
    return px_buf_reserve(&b->small_arena, cap);
}

static bterm_bufs_t *bt_bufs(pidx_builder *b, bterm_t *t, int create);

static int bt_flush_block(pidx_builder *b, bterm_t *t) {
    bblk_t *k = t->blk;
    if (!k || k->n == 0)
        return PIDX_OK;
    px_buf_t block = {0};
    px_buf_t occbuf = {0};
    int rc = PIDX_ERR_NOMEM;
    uint32_t gaps[PX_POST_BLOCK];
    uint32_t seqd[PX_POST_BLOCK * PX_OCC_STORE_CAP];
    uint32_t n_occ = 0;
    uint32_t block_max_tf = 0;
    for (uint32_t i = 1; i < k->n; i++)
        gaps[i - 1] = k->docs[i] - k->docs[i - 1];
    for (uint32_t i = 0; i < k->n; i++) {
        if (k->tfs[i] > block_max_tf)
            block_max_tf = k->tfs[i];
        uint32_t prev_seq = 0;
        uint32_t n_here = k->occ_off[i + 1] - k->occ_off[i];
        for (uint32_t li = 0; li < n_here; li++) {
            uint32_t at = k->occ_off[i] + li;
            uint32_t seq = k->seqs[at];
            seqd[n_occ] = seq - prev_seq;
            prev_seq = seq;
            n_occ++;
        }
    }
    /* Two entry streams, not three: an occurrence count is always
     * min(tf, PX_OCC_STORE_CAP), so it is derived at read time instead of
     * being stored (v5). */
    if (pack_for(gaps, k->n - 1, &block) != 0 ||
        pack_for(k->tfs, k->n, &block) != 0 ||
        pack_for(seqd, n_occ, &occbuf) != 0)
        goto done;
    {
        uint8_t hdr[PX_POST_HDR];
        (void)block_max_tf;
        px_put_u32le(hdr + 0, k->docs[0]);
        px_put_u32le(hdr + 4, k->docs[k->n - 1]);
        px_put_u32le(hdr + 8, 0u); /* max_norm patched at finish */
        px_put_u16le(hdr + 12, (uint16_t)block.len);
        px_put_u16le(hdr + 14, (uint16_t)occbuf.len);
        bterm_bufs_t *tb = bt_bufs(b, t, 1);
        if (!tb)
            goto done;
        if (px_buf_push(&tb->posts, hdr, sizeof hdr) != 0 ||
            px_buf_push(&tb->posts, block.data, block.len) != 0)
            goto done;
        if (occbuf.len && px_buf_push(&tb->occs, occbuf.data, occbuf.len) != 0)
            goto done;
    }
    rc = PIDX_OK;
    k->n = 0;
    k->occ_n = 0;
done:
    px_buf_free(&block);
    px_buf_free(&occbuf);
    return rc;
}

static int bt_blk_add(bterm_t *t, uint32_t docid, uint32_t tf,
                      const uint32_t *seqs, const uint32_t *lines,
                      uint32_t n_lines) {
    bblk_t *k = t->blk;
    if (n_lines && k->occ_n + n_lines > k->occ_cap) {
        uint32_t ncap = k->occ_cap ? k->occ_cap : PX_POST_BLOCK;
        while (ncap < k->occ_n + n_lines)
            ncap *= 2;
        if (ncap > PX_POST_BLOCK * PX_OCC_STORE_CAP)
            ncap = PX_POST_BLOCK * PX_OCC_STORE_CAP;
        uint32_t *ns = (uint32_t *)realloc(k->seqs, (size_t)ncap * sizeof *ns);
        if (!ns)
            return PIDX_ERR_NOMEM;
        k->seqs = ns;
        uint32_t *nl = (uint32_t *)realloc(k->lines, (size_t)ncap * sizeof *nl);
        if (!nl)
            return PIDX_ERR_NOMEM;
        k->lines = nl;
        k->occ_cap = ncap;
    }
    k->docs[k->n] = docid;
    k->tfs[k->n] = tf;
    k->occ_off[k->n] = k->occ_n;
    k->n++;
    k->occ_off[k->n] = k->occ_n;
    if (n_lines) {
        if (k->occ_n + n_lines > PX_POST_BLOCK * PX_OCC_STORE_CAP)
            return PIDX_ERR_TOO_LARGE;
        memcpy(k->seqs + k->occ_n, seqs, (size_t)n_lines * sizeof(uint32_t));
        memcpy(k->lines + k->occ_n, lines, (size_t)n_lines * sizeof(uint32_t));
        k->occ_n += n_lines;
        k->occ_off[k->n] = k->occ_n;
    }
    return PIDX_OK;
}

/* Copy a term into the builder's chunked string pool; the pointer stays
 * valid for the builder's lifetime (a 140k-term corpus would otherwise pay
 * 140k allocations plus headers and fragmentation). */
static char *bt_str_alloc(pidx_builder *b, const char *s, uint32_t len) {
    size_t need = (size_t)len + 1;
    struct str_chunk *ch = b->str_chunk;
    if (!ch || ch->used + need > ch->cap) {
        size_t cap = 64u << 10;
        if (need > cap)
            cap = need;
        ch = (struct str_chunk *)malloc(sizeof *ch + cap);
        if (!ch)
            return NULL;
        ch->next = b->str_chunk;
        ch->used = 0;
        ch->cap = cap;
        b->str_chunk = ch;
    }
    /* Chunks never move, so previously returned pointers stay valid -- the
     * whole point of pooling instead of  realloc'ing one buffer. */
    char *out = ch->data + ch->used;
    memcpy(out, s, len);
    out[len] = '\0';
    ch->used += need;
    return out;
}

/* Per-term block buffers, created on first use. */
static bterm_bufs_t *bt_bufs(pidx_builder *b, bterm_t *t, int create) {
    if (t->bufs_idx != UINT32_MAX)
        return &b->term_bufs[t->bufs_idx];
    if (!create)
        return NULL;
    if (b->n_term_bufs == b->cap_term_bufs) {
        uint32_t ncap = b->cap_term_bufs ? b->cap_term_bufs * 2 : 1024;
        bterm_bufs_t *nb =
            (bterm_bufs_t *)realloc(b->term_bufs, (size_t)ncap * sizeof *nb);
        if (!nb)
            return NULL;
        memset(nb + b->cap_term_bufs, 0,
               (size_t)(ncap - b->cap_term_bufs) * sizeof *nb);
        b->term_bufs = nb;
        b->cap_term_bufs = ncap;
    }
    t->bufs_idx = b->n_term_bufs++;
    return &b->term_bufs[t->bufs_idx];
}

static int bterm_push_posting(pidx_builder *b, bterm_t *t, uint32_t docid,
                              uint32_t tf,
                              const uint32_t *seqs, const uint32_t *lines,
                              uint32_t n_lines) {
    if (t->df < PX_INLINE_MAX) {
        /* Reserve 2 slots, not PX_INLINE_MAX: on a real corpus most terms
         * have one or two postings, and 16 slots each cost 71 MiB for 140k
         * identifiers. */
        if (t->df + 1 > t->small_cap) {
            uint32_t ncap = t->small_cap ? t->small_cap * 2 : 2;
            if (ncap > PX_INLINE_MAX)
                ncap = PX_INLINE_MAX;
            size_t bytes = (size_t)ncap * sizeof(bposting_t);
            if (bt_arena_reserve(b, bytes) != 0)
                return PIDX_ERR_NOMEM;
            uint32_t at = (uint32_t)b->small_arena.len;
            b->small_arena.len += bytes;
            memset(b->small_arena.data + at, 0, bytes);
            if (t->small_idx != UINT32_MAX && t->df)
                memcpy(b->small_arena.data + at,
                       b->small_arena.data + t->small_idx,
                       (size_t)t->df * sizeof(bposting_t));
            t->small_idx = at;
            t->small_cap = ncap;
            (void)at;
        }
        /* Append the occurrence bytes first: the arena may reallocate, so
         * the slot pointer must be taken afterwards. */
        uint32_t occ_off = 0;
        if (n_lines) {
            size_t bytes = (size_t)n_lines * 2 * sizeof(uint32_t);
            if (bt_arena_reserve(b, bytes) != 0)
                return PIDX_ERR_NOMEM;
            occ_off = (uint32_t)b->small_arena.len;
            b->small_arena.len += bytes;
            uint32_t *pool = (uint32_t *)(void *)(b->small_arena.data + occ_off);
            memcpy(pool, lines, (size_t)n_lines * sizeof(uint32_t));
            memcpy(pool + n_lines, seqs, (size_t)n_lines * sizeof(uint32_t));
        }
        bposting_t *p = (bposting_t *)(void *)(b->small_arena.data +
                                               t->small_idx +
                                               (size_t)t->df *
                                                   sizeof(bposting_t));
        p->docid = docid;
        p->tf = tf;
        p->n_lines = n_lines;
        p->occ_off = occ_off;
        t->df++;
        return PIDX_OK;
    }
    if (!t->blk) {
        /* Crossing the inline threshold: this term is block-encoded from
         * now on, so the bounded raw list becomes the first blocks. */
        t->blk = (bblk_t *)calloc(1, sizeof *t->blk);
        if (!t->blk)
            return PIDX_ERR_NOMEM;
        for (uint32_t i = 0; i < t->df; i++) {
            bposting_t *p = (bposting_t *)(void *)(b->small_arena.data +
                                                   t->small_idx +
                                                   (size_t)i *
                                                       sizeof(bposting_t));
            uint32_t *pool = p->n_lines
                                 ? (uint32_t *)(void *)(b->small_arena.data +
                                                        p->occ_off)
                                 : NULL;
            int rc = bt_blk_add(t, p->docid, p->tf, pool ? pool + p->n_lines : NULL,
                                pool, p->n_lines);
            if (rc != PIDX_OK)
                return rc;
        }
        t->small_idx = UINT32_MAX;
        t->small_cap = 0;
    }
    if (t->blk->n == PX_POST_BLOCK) {
        int rc = bt_flush_block(b, t);
        if (rc != PIDX_OK)
            return rc;
    }
    t->df++;
    return bt_blk_add(t, docid, tf, seqs, lines, n_lines);
}

/* Recompute each stored block's score bound now that the corpus average
 * document length is known. The bound is the block's largest BM25
 * length-normalized tf, so it has to be derived from the packed entries;
 * gaps and tfs are the first two streams of the payload. */
static int builder_patch_bounds(const pidx_builder *b, bterm_t *t) {
    if (t->bufs_idx == UINT32_MAX)
        return 0;
    const bterm_bufs_t *tb = &b->term_bufs[t->bufs_idx];
    uint8_t *p = tb->posts.data;
    uint8_t *end = tb->posts.data + tb->posts.len;
    uint32_t blk_idx = 0;
    while (p && p + PX_POST_HDR <= end) {
        /* v7 layout: count derived from df and block index */
        uint64_t consumed = (uint64_t)blk_idx * PX_POST_BLOCK;
        uint32_t n = t->df > consumed ? (uint32_t)(t->df - consumed) : 0;
        if (n > PX_POST_BLOCK)
            n = PX_POST_BLOCK;
        blk_idx++;
        uint32_t entry_len = px_get_u16le(p + 12);
        uint32_t first = px_get_u32le(p + 0);
        const uint8_t *ep = p + PX_POST_HDR;
        const uint8_t *eend = ep + entry_len;
        uint32_t gaps[PX_POST_BLOCK];
        uint32_t tfs[PX_POST_BLOCK];
        size_t used = unpack_for(ep, eend, n ? n - 1 : 0, gaps);
        if (!used)
            return -1;
        if (!unpack_for(ep + used, eend, n, tfs))
            return -1;
        float max_norm = 0.0f;
        uint32_t doc = first;
        for (uint32_t i = 0; i < n; i++) {
            if (i)
                doc += gaps[i - 1];
            double f = (double)tfs[i];
            double norm = (f * 2.2) / (f + b->k_scratch[doc - b->docid_base]);
            if ((float)norm > max_norm)
                max_norm = (float)norm;
        }
        uint32_t bits;
        memcpy(&bits, &max_norm, 4);
        px_put_u32le(p + 8, bits); /* v7: max_norm lives at +8 */
        p += PX_POST_HDR + entry_len;
    }
    return 0;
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
    char *dup = bt_str_alloc(b, s, len);
    if (!dup)
        return NULL;
    at = (uint32_t)(h & (b->table_size - 1));
    while (b->terms[at].term)
        at = (at + 1) & (b->table_size - 1);
    bterm_t *t = &b->terms[at];
    memset(t, 0, sizeof *t);
    t->term = dup;
    t->len = len;
    t->hash = h;
    t->small_idx = UINT32_MAX;
    t->bufs_idx = UINT32_MAX;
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

    /* LIDX: record where each line starts, as (seq_delta, line_delta) from
     * the previous transition. A doc with no transition is one line. */
    if (b->n_docs + 2 > b->lidx_off_cap) {
        uint32_t ncap = b->lidx_off_cap ? b->lidx_off_cap * 2 : 1024;
        while (ncap < b->n_docs + 2)
            ncap *= 2;
        uint64_t *no = (uint64_t *)realloc(b->lidx_off, ncap * sizeof *no);
        if (!no)
            return PIDX_ERR_NOMEM;
        b->lidx_off = no;
        b->lidx_off_cap = ncap;
    }
    b->lidx_off[b->n_docs] = b->lidx.len;
    {
        uint32_t prev_seq = 0, prev_line = 1;
        for (uint32_t t = 0; t < n_toks; t++) {
            if (t && toks[t].seq == toks[t - 1].seq)
                continue; /* views of the same raw token share seq and line */
            if (toks[t].line == prev_line)
                continue;
            uint8_t vb[10];
            size_t vn = px_varint_put(vb, toks[t].seq - prev_seq);
            if (px_buf_push(&b->lidx, vb, vn) != 0)
                return PIDX_ERR_NOMEM;
            vn = px_varint_put(vb, toks[t].line - prev_line);
            if (px_buf_push(&b->lidx, vb, vn) != 0)
                return PIDX_ERR_NOMEM;
            prev_seq = toks[t].seq;
            prev_line = toks[t].line;
        }
    }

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
            if (b->terms[i].term && b->terms[i].blk) {
                free(b->terms[i].blk->seqs);
                free(b->terms[i].blk->lines);
                free(b->terms[i].blk);
            }
        }
    }
    for (uint32_t i = 0; i < b->n_term_bufs; i++) {
        px_buf_free(&b->term_bufs[i].posts);
        px_buf_free(&b->term_bufs[i].occs);
    }
    free(b->term_bufs);
    {
        struct str_chunk *ch = b->str_chunk;
        while (ch) {
            struct str_chunk *next = ch->next;
            free(ch);
            ch = next;
        }
    }
    px_buf_free(&b->small_arena);
    px_buf_free(&b->scratch_lower);
    px_buf_free(&b->lidx);
    free(b->lidx_off);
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
    uint64_t *post_off = NULL, *post_len = NULL, *occ_base = NULL;
    px_buf_t block = {0};
    px_buf_t occbuf = {0};
    px_buf_t posibuf = {0}; /* occurrences, block-order, separate */

    uint32_t n_terms = 0;
    for (uint32_t i = 0; i < b->table_size; i++)
        if (b->terms[i].term)
            n_terms++;
    sorted = (bterm_t **)malloc((n_terms ? n_terms : 1) * sizeof *sorted);
    post_off = (uint64_t *)calloc(n_terms ? n_terms : 1, sizeof(uint64_t));
    post_len = (uint64_t *)calloc(n_terms ? n_terms : 1, sizeof(uint64_t));
    occ_base = (uint64_t *)calloc(n_terms ? n_terms : 1, sizeof(uint64_t));
    if (!sorted || !post_off || !post_len || !occ_base)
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

    px_section_t secs[8];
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
    /* Close every term's partial block, then patch the score bounds now
     * that the average document length is final. */
    for (uint32_t t = 0; t < n_terms; t++) {
        bterm_t *term = sorted[t];
        if (!term->blk)
            continue;
        if (bt_flush_block(b, term) != PIDX_OK)
            goto done;
        if (builder_patch_bounds(b, term) != 0)
            goto done;
    }
    uint64_t posi_at = 0;
    for (uint32_t t = 0; t < n_terms; t++) {
        bterm_t *term = sorted[t];
        const bterm_bufs_t *tb = bt_bufs(b, term, 0);
        bposting_t *slots =
            term->small_idx == UINT32_MAX
                ? NULL
                : (bposting_t *)(void *)(b->small_arena.data + term->small_idx);
        post_off[t] = px_writer_tell(&w);
        occ_base[t] = posi_at;
        posi_at += tb ? tb->occs.len : 0;
        if (term->df <= PX_INLINE_MAX) {
            /* Inline stream: raw varint deltas, no block headers. */
            block.len = 0;
            for (uint32_t x = 0; x < term->df; x++) {
                bposting_t *post = &slots[x];
                uint32_t prev_doc = x ? slots[x - 1].docid : 0;
                uint8_t vb[10];
                size_t vn = px_varint_put(vb, post->docid - prev_doc);
                if (px_buf_push(&block, vb, vn) != 0)
                    goto done;
                vn = px_varint_put(vb, post->tf);
                if (px_buf_push(&block, vb, vn) != 0)
                    goto done;
                uint32_t *pool = post->n_lines
                                     ? (uint32_t *)(void *)(b->small_arena.data +
                                                            post->occ_off)
                                     : NULL;
                uint64_t prev_seq = 0;
                for (uint32_t li = 0; li < post->n_lines; li++) {
                    vn = px_varint_put(vb, pool[post->n_lines + li] - prev_seq);
                    prev_seq = pool[post->n_lines + li];
                    if (px_buf_push(&block, vb, vn) != 0)
                        goto done;
                }
            }
            if (block.len &&
                px_writer_write(&w, block.data, block.len) != 0)
                goto done;
            post_len[t] = px_writer_tell(&w) - post_off[t];
            continue;
        }
        if (tb && tb->posts.len &&
            px_writer_write(&w, tb->posts.data, tb->posts.len) != 0)
            goto done;
        post_len[t] = px_writer_tell(&w) - post_off[t];
    }
    secs[n_secs].len = px_writer_tell(&w) - post_start;
    n_secs++;

    if (px_writer_align8(&w) != 0)
        goto done;
    secs[n_secs].offset = px_writer_tell(&w);
    memcpy(secs[n_secs].fourcc, "POSI", 4);
    secs[n_secs].len = posi_at;
    /* Occurrences stream term by term from the per-term POSI bytes: no
     * whole-section copy is materialized. */
    for (uint32_t t = 0; t < n_terms; t++) {
        const bterm_bufs_t *tb = bt_bufs(b, sorted[t], 0);
        if (tb && tb->occs.len &&
            px_writer_write(&w, tb->occs.data, tb->occs.len) != 0)
            goto done;
    }
    n_secs++;

    /* LIDX: (n_docs + 1) u32 payload offsets, then the encoded transitions */
    if (px_writer_align8(&w) != 0)
        goto done;
    secs[n_secs].offset = px_writer_tell(&w);
    memcpy(secs[n_secs].fourcc, "LIDX", 4);
    b->lidx_off[b->n_docs] = b->lidx.len;
    {
        uint64_t off_base = 0;
        for (uint32_t d = 0; d <= b->n_docs; d++) {
            uint8_t vb[4];
            px_put_u32le(vb, (uint32_t)(b->lidx_off[d] - off_base));
            if (px_writer_write(&w, vb, 4) != 0)
                goto done;
        }
        if (b->lidx.len &&
            px_writer_write(&w, b->lidx.data, b->lidx.len) != 0)
            goto done;
    }
    secs[n_secs].len = px_writer_tell(&w) - secs[n_secs].offset;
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
        /* restart offset table (u16 per restart, offsets from block) */
        uint32_t nrst = (chunk + PX_TERM_RESTART - 1) / PX_TERM_RESTART;
        size_t tbl_at = occbuf.len;
        {
            uint8_t zero[2] = {0, 0};
            for (uint32_t r = 0; r < nrst; r++)
                if (px_buf_push(&occbuf, zero, 2) != 0)
                    goto done;
        }
        uint16_t rst_off[PX_TERM_BLOCK / PX_TERM_RESTART + 1];
        const char *prev = first->term;
        uint32_t prev_len = first->len;
        for (uint32_t x = 0; x < chunk; x++) {
            bterm_t *term = sorted[base + x];
            uint32_t limit = prev_len < term->len ? prev_len : term->len;
            uint32_t shared = 0;
            int at_restart = (x % PX_TERM_RESTART) == 0;
            if (at_restart) {
                rst_off[x / PX_TERM_RESTART] = (uint16_t)(occbuf.len - tbl_at);
            } else {
                while (shared < limit && prev[shared] == term->term[shared])
                    shared++;
            }
            uint32_t suffix_len = term->len - shared;
            uint8_t eh[2];
            eh[0] = (uint8_t)shared;
            eh[1] = (uint8_t)suffix_len;
            uint8_t fx[16];
            px_put_u32le(fx + 0, term->df <= PX_INLINE_MAX
                                     ? (term->df | PX_DF_INLINE)
                                     : term->df);
            px_put_u32le(fx + 4, (uint32_t)post_off[base + x]);
            px_put_u32le(fx + 8, (uint32_t)post_len[base + x]);
            px_put_u32le(fx + 12, (uint32_t)occ_base[base + x]);
            if (px_buf_push(&occbuf, eh, 2) != 0 ||
                px_buf_push(&occbuf, term->term + shared, suffix_len) != 0 ||
                px_buf_push(&occbuf, fx, 16) != 0)
                goto done;
            prev = term->term;
            prev_len = term->len;
        }
        {
            uint8_t tb[2];
            for (uint32_t r = 0; r < nrst; r++) {
                px_put_u16le(tb, rst_off[r]);
                memcpy(occbuf.data + tbl_at + r * 2, tb, 2);
            }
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
    free(occ_base);
    free(sorted);
    px_buf_free(&block);
    px_buf_free(&occbuf);
    px_buf_free(&posibuf);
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
    pthread_mutex_t idx_mu;
    int idx_mu_ready;
    _Atomic int term_index_built;
    _Atomic int term_index_failed; /* damaged TERM: do not retry per lookup */
    uint32_t *doc_lens; /* lazily materialized token_len per doc */
    _Atomic int doc_lens_built;
    /* Lazily materialized BM25 K per doc = k1*(1-b+b*dl/avg). Same
     * expression as bm25_k(), evaluated once per doc instead of once per
     * scored posting: on real code no block is skippable, so every posting
     * is scored and that division was ~20 cycles per posting. */
    double *doc_k;
    _Atomic int doc_k_built;
    uint64_t docid_base;
    uint64_t posi_off; /* POSI section offset (occurrences) */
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
    uint64_t occ_base; /* this term's start inside POSI */
    int inline_postings; /* df<=PX_INLINE_MAX: raw stream at post_off */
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
    /* restart table: jump to the nearest restart ≤ x so a lookup
     * decodes at most PX_TERM_RESTART entries (the front-coded walk
     * was 31% of query time before this). */
    /* restart table: offsets already include the table itself */
    const uint8_t *tbl = p;
    uint32_t rst = x / PX_TERM_RESTART;
    uint32_t start_i = rst * PX_TERM_RESTART;
    p += px_get_u16le(tbl + rst * 2); /* offset already includes table */
    cur_len = 0; /* restart entry carries a full key */
    for (uint32_t i = start_i; i <= x; i++) {
        if (p + 2 > end)
            return -1;
        uint32_t shared = p[0];
        uint32_t suffix_len = p[1];
        p += 2;
        if (p + suffix_len + 16 > end || shared > cur_len ||
            shared + suffix_len > PX_TERM_MAX)
            return -1;
        if (i == x) {
            memcpy(buf + shared, p, suffix_len);
            *out_len = shared + suffix_len;
            p += suffix_len;
            {
                uint32_t dfraw = px_get_u32le(p);
                meta->inline_postings = (dfraw & PX_DF_INLINE) ? 1 : 0;
                meta->df = dfraw & ~PX_DF_INLINE;
            }
            meta->post_off = px_get_u32le(p + 4);
            meta->post_len = px_get_u32le(p + 8);
            meta->occ_base = px_get_u32le(p + 12);
            meta->ordinal = 0; /* filled by caller */
            buf[*out_len] = '\0';
            return 0;
        }
        /* advance reconstruction to entry i's term */
        memcpy(buf + shared, p, suffix_len);
        cur_len = shared + suffix_len;
        buf[cur_len] = '\0';
        p += suffix_len + 16;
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
            /* A damaged directory can point anywhere: clamp the posting and
             * occurrence ranges to their own sections so a corrupt file
             * produces an error instead of reading past the mapping. */
            const px_section_t *ps = reader_section(r, "POST");
            const px_section_t *os = reader_section(r, "POSI");
            if (!ps)
                return -1;
            uint64_t post_end = ps->offset + ps->len;
            if (meta.post_off > post_end ||
                (uint64_t)meta.post_len > post_end - meta.post_off)
                return -1;
            if (meta.inline_postings) {
                if (meta.df > PX_INLINE_MAX)
                    return -1;
            } else {
                uint64_t cap_blocks =
                    (uint64_t)(meta.post_len / PX_POST_HDR) + 1;
                if ((uint64_t)meta.df > cap_blocks * PX_POST_BLOCK)
                    return -1;
            }
            if (os) {
                if (meta.occ_base > os->offset + os->len)
                    return -1;
            } else if (!meta.inline_postings) {
                return -1; /* block postings need an occurrence section */
            }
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
    if (atomic_load_explicit(&r->term_index_failed, memory_order_acquire))
        return -1; /* a damaged TERM section must not be re-parsed per lookup */
    pthread_mutex_lock(&r->idx_mu);
    if (r->term_index_built) {
        pthread_mutex_unlock(&r->idx_mu);
        return 0;
    }
    int rc = -1;
    uint32_t *offs = NULL;
    const char **firsts = NULL;
    uint32_t *lens = NULL;
    const px_section_t *term_sec = reader_section(r, "TERM");
    if (!term_sec)
        goto done;
    uint32_t cap_blocks =
        (uint32_t)((r->term_count + PX_TERM_BLOCK - 1) / PX_TERM_BLOCK);
    if (cap_blocks == 0)
        cap_blocks = 1;
    /* Build into locals and publish only on success: on a damaged section the
     * lookups retry, and publishing early would leak one array set per retry
     * (found by the ASan gate). */
    offs = (uint32_t *)malloc(cap_blocks * sizeof(uint32_t));
    firsts = (const char **)malloc(cap_blocks * sizeof(char *));
    lens = (uint32_t *)malloc(cap_blocks * sizeof(uint32_t));
    if (!offs || !firsts || !lens)
        goto done_alloc;
    {
        uint64_t pos = term_sec->offset;
        uint64_t sec_end = term_sec->offset + term_sec->len;
        uint32_t nb = 0;
        while (pos < sec_end) {
            if (pos + 4 > sec_end)
                goto done_alloc;
            uint32_t first_len = px_get_u32le(r->base + pos);
            if (first_len > PX_TERM_MAX ||
                pos + 4 + first_len + 4 > sec_end)
                goto done_alloc;
            if (nb >= cap_blocks) {
                goto done_alloc;
            }
            offs[nb] = (uint32_t)pos;
            firsts[nb] = (const char *)(r->base + pos + 4);
            lens[nb] = first_len;
            nb++;
            pos += 4 + first_len;
            uint32_t n = px_get_u32le(r->base + pos);
            pos += 4;
            pos += (uint64_t)((n + PX_TERM_RESTART - 1) / PX_TERM_RESTART) * 2;
            if (pos > sec_end)
                goto done_alloc;
            for (uint32_t x = 0; x < n; x++) {
                if (pos + 2 > sec_end)
                    goto done_alloc;
                uint32_t suffix_len = r->base[pos + 1];
                pos += 2 + suffix_len + 16;
                if (pos > sec_end)
                    goto done_alloc;
            }
        }
        r->block_offs = offs;
        r->block_first = firsts;
        r->block_first_len = lens;
        r->n_blocks = nb;
        offs = NULL;
        firsts = NULL;
        lens = NULL;
    }
    atomic_store_explicit(&r->term_index_built, 1, memory_order_release);
    rc = 0;
done_alloc:
    free(offs);
    free(firsts);
    free(lens);
done:
    if (rc != 0)
        atomic_store_explicit(&r->term_index_failed, 1, memory_order_release);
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

static double bm25_k(uint32_t doc_len, double avg_len);

static int ensure_doc_k(pidx_reader *r) {
    if (atomic_load_explicit(&r->doc_k_built, memory_order_acquire))
        return 0;
    if (ensure_doc_lens(r) != 0)
        return -1;
    pthread_mutex_lock(&r->idx_mu);
    if (r->doc_k_built) {
        pthread_mutex_unlock(&r->idx_mu);
        return 0;
    }
    int rc = -1;
    r->doc_k = (double *)malloc((r->doc_count ? r->doc_count : 1) *
                                sizeof(double));
    if (!r->doc_k)
        goto done;
    {
        double avg_len = pidx_avg_doc_len(r);
        for (uint64_t d = 0; d < r->doc_count; d++)
            r->doc_k[d] = bm25_k(r->doc_lens[d], avg_len);
    }
    atomic_store_explicit(&r->doc_k_built, 1, memory_order_release);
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
    {
        const px_section_t *posi_sec = reader_section(r, "POSI");
        r->posi_off = posi_sec ? posi_sec->offset : 0;
    }
    {
        /* A lean open skips the CRC, so the cheap structural invariants are
         * checked here: the doc store must be able to hold doc_count entries
         * and the term block directory must fit inside TERM. */
        const px_section_t *docs_sec = reader_section(r, "DOCS");
        const px_section_t *term_sec = reader_section(r, "TERM");
        if (!docs_sec ||
            docs_sec->len < (uint64_t)r->doc_count * PX_DOC_ENTRY) {
            local_err = PIDX_ERR_FORMAT;
            goto done;
        }
        if (!term_sec || term_sec->len == 0) {
            local_err = PIDX_ERR_FORMAT;
            goto done;
        }
    }
    {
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
    free(r->doc_k);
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
    uint32_t payload_len; /* POST stride: entries only (v4+) */
    uint32_t occ_len;     /* occurrence bytes, located in POSI */
    uint32_t entry_len;   /* v3: entries-only prefix length */
    uint32_t first_doc, last_doc;
    uint32_t docs[PX_POST_BLOCK];
    uint32_t tfs[PX_POST_BLOCK];
    uint32_t pos;
    int decoded;
    int active;
    double idf;
    uint32_t blk_idx;
    uint32_t df; /* posting count, used to pick the driving term */
    int inline_term; /* postings came from the inline stream */
    uint32_t inline_df;
    uint32_t ordinal;
    uint64_t *blk_total;
    uint64_t meta_post_off;
    uint64_t meta_post_len;
    pidx_query_metrics_t *metrics;
} cursor_t;

struct pidx_scratch {
    pidx_query_metrics_t metrics;
    uint64_t blk_total;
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

/* Line number of one token sequence position, from the doc's LIDX slice.
 * The slice holds (seq_delta, line_delta) transitions from (0, 1), so a doc
 * with no transitions is one line. */
static uint32_t reader_line_for_seq(const pidx_reader *r, uint32_t docid,
                                    uint32_t seq) {
    const px_section_t *ls = reader_section(r, "LIDX");
    if (!ls || docid >= r->doc_count)
        return 1;
    uint32_t off0 = px_get_u32le(r->base + ls->offset + 4u * docid);
    uint32_t off1 = px_get_u32le(r->base + ls->offset + 4u * (docid + 1));
    const uint8_t *base =
        r->base + ls->offset + 4u * (uint32_t)(r->doc_count + 1);
    const uint8_t *p = base + off0;
    const uint8_t *end = base + off1;
    uint32_t cur_seq = 0, cur_line = 1;
    while (p < end) {
        uint64_t ds = 0, dl = 0;
        size_t used = px_varint_get(p, end, &ds);
        if (!used)
            break;
        p += used;
        used = px_varint_get(p, end, &dl);
        if (!used)
            break;
        p += used;
        uint32_t ns = cur_seq + (uint32_t)ds;
        uint32_t nl = cur_line + (uint32_t)dl;
        if (ns > seq)
            break;
        cur_seq = ns;
        cur_line = nl;
    }
    return cur_line;
}

/* Decode an inline posting stream (df <= PX_INLINE_MAX): varints of
 * docid_delta, tf, then min(tf, cap) x seq_delta (v6: no line deltas).
 * If occ_doc != UINT32_MAX, also collect occs for that docid. */
static int inline_scan(const pidx_reader *r, const term_meta_t *meta,
                       uint32_t *docs, uint32_t *tfs, uint32_t *noccs,
                       uint32_t occ_doc, uint32_t *seqs_out,
                       uint32_t *lines_out, uint32_t cap, uint32_t *n_out) {
    const uint8_t *p = r->base + meta->post_off;
    const uint8_t *end = p + meta->post_len;
    uint32_t doc = 0;
    if (n_out)
        *n_out = 0;
    for (uint32_t i = 0; i < meta->df; i++) {
        uint64_t d = 0, tf = 0;
        size_t used;
        used = px_varint_get(p, end, &d);
        if (!used)
            return -1;
        p += used;
        doc += (uint32_t)d;
        used = px_varint_get(p, end, &tf);
        if (!used)
            return -1;
        p += used;
        /* v5+: occurrence count is min(tf, PX_OCC_STORE_CAP) */
        uint64_t nocc = tf < PX_OCC_STORE_CAP ? tf : PX_OCC_STORE_CAP;
        if (i < PX_INLINE_MAX) {
            if (docs)
                docs[i] = doc;
            if (tfs)
                tfs[i] = (uint32_t)tf;
            if (noccs)
                noccs[i] = (uint32_t)nocc;
        }
        uint64_t seq = 0;
        for (uint64_t k = 0; k < nocc; k++) {
            uint64_t a = 0;
            used = px_varint_get(p, end, &a);
            if (!used)
                return -1;
            p += used;
            seq += a;
            if (occ_doc == doc && n_out && *n_out < cap) {
                /* seqs and lines are independently optional: asking for lines
                 * only (pidx_doc_term_lines) must not be silently empty. */
                if (seqs_out)
                    seqs_out[*n_out] = (uint32_t)seq;
                if (lines_out)
                    lines_out[*n_out] =
                        reader_line_for_seq(r, doc, (uint32_t)seq);
                (*n_out)++;
            }
        }
    }
    return 0;
}

/* Read one v7 block header. The posting count is derived from the term's df
 * and this block's index (all blocks are full except the last). */
static void post_hdr_read(const pidx_reader *r, uint64_t off, uint32_t blk_idx,
                          uint64_t df, uint32_t *n_out, uint32_t *entry_len,
                          uint32_t *occ_len, uint32_t *first, uint32_t *last) {
    const uint8_t *p = r->base + off;
    uint64_t consumed = (uint64_t)blk_idx * PX_POST_BLOCK;
    uint32_t n = df > consumed ? (uint32_t)(df - consumed) : 0;
    if (n > PX_POST_BLOCK)
        n = PX_POST_BLOCK;
    *n_out = n;
    if (entry_len)
        *entry_len = px_get_u16le(p + 12);
    if (occ_len)
        *occ_len = px_get_u16le(p + 14);
    *first = px_get_u32le(p + 0);
    *last = px_get_u32le(p + 4);
}

static int cursor_load_header(const pidx_reader *r, cursor_t *c) {
    if (c->inline_term) {
        /* Inline stream: decode all postings once into arrays, then the
         * cursor behaves like a fully-decoded single block. */
        term_meta_t m;
        m.df = c->inline_df;
        m.post_off = c->meta_post_off;
        m.post_len = c->meta_post_len;
        m.occ_base = 0;
        m.inline_postings = 1;
        m.ordinal = c->ordinal;
        if (inline_scan(r, &m, c->docs, c->tfs, NULL, UINT32_MAX, NULL,
                        NULL, 0, NULL) != 0) {
            c->active = 0;
            return -1;
        }
        c->n = m.df;
        c->entry_len = 0;
        c->payload_len = 0;
        c->first_doc = m.df ? c->docs[0] : 0;
        c->last_doc = m.df ? c->docs[m.df - 1] : 0;
        c->pos = 0;
        c->decoded = 1;
        c->active = 1;
        c->block_max_norm = 0.0f; /* bounds unused for inline terms */
        if (c->metrics)
            c->metrics->blocks_seen++;
        return 0;
    }
    if (c->block_off + PX_POST_HDR > c->post_end) {
        c->active = 0;
        return -1;
    }
    const uint8_t *p = r->base + c->block_off;
    {
        uint32_t bits = px_get_u32le(p + 8);
        memcpy(&c->block_max_norm, &bits, 4);
    }
    /* Count is derived: every block holds PX_POST_BLOCK except the last. */
    {
        uint64_t consumed = (uint64_t)c->blk_idx * PX_POST_BLOCK;
        c->n = c->df > consumed ? (uint32_t)(c->df - consumed) : 0;
        if (c->n > PX_POST_BLOCK)
            c->n = PX_POST_BLOCK;
    }
    c->entry_len = px_get_u16le(p + 12);
    c->occ_len = px_get_u16le(p + 14);
    c->payload_len = c->entry_len; /* POST holds entries only */
    c->first_doc = px_get_u32le(p + 0);
    c->last_doc = px_get_u32le(p + 4);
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
    size_t used;
    const uint8_t *q = p;
    used = unpack_for(q, end, c->n ? c->n - 1 : 0, gaps);
    if (!used)
        return -1;
    q += used;
    /* payload holds gaps then tfs only (v5); occurrence counts derive */
    if (!unpack_for(q, end, c->n, c->tfs))
        return -1;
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
    if (c->inline_term) {
        c->active = 0;
        return;
    }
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

static int hit_worse(const pidx_hit *a, const pidx_hit *b) {
    /* true if a ranks below b (lower score, or equal score & higher id) */
    if (a->score != b->score)
        return a->score < b->score;
    return a->docid > b->docid;
}

/* Tokenize `query` into lowercased, de-duplicated AND terms.
 *
 * Only the raw token itself becomes a term. Indexing additionally emits
 * snake/camel sub-views of every token, but those views come from the same
 * occurrence, so for each view v of a token t: docs(t) is a subset of
 * docs(v). An AND over raw tokens therefore already implies every view
 * constraint -- including them again cannot remove a document, it only
 * traverses extra posting lists (a saturated view such as "term" can be
 * the whole corpus) and adds the same occurrence's BM25 mass a second
 * time. Views stay an indexing-side recall aid. */
static int query_tokenize(pidx_scratch *s, const char *query,
                          uint32_t *n_terms_out) {
    px_buf_t *tb = &s->terms_buf;
    tb->len = 0;
    uint32_t n_terms = 0;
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
        if (len < PX_TERM_MIN || len > PX_TERM_MAX)
            continue;
        char low[PX_TERM_MAX + 1];
        for (size_t x = 0; x < len; x++)
            low[x] = px_lower(raw[x]);
        int dup = 0;
        for (uint32_t t = 0; t < n_terms; t++) {
            if (s->term_lens[t] == len &&
                memcmp(tb->data + s->term_offs[t], low, len) == 0) {
                dup = 1;
                break;
            }
        }
        if (dup)
            continue;
        s->term_offs[n_terms] = (uint32_t)tb->len;
        s->term_lens[n_terms] = (uint32_t)len;
        if (px_buf_push(tb, low, len) != 0)
            return PIDX_ERR_NOMEM;
        if (px_buf_push(tb, "", 1) != 0)
            return PIDX_ERR_NOMEM;
        n_terms++;
    }
    *n_terms_out = n_terms;
    return PIDX_OK;
}

/* Resolve tokenized terms into cursors (idf, block header, inline
 * stream). Returns 1 when a term is absent from the index (AND means no
 * hits, not an error) and 0 once every term has a live cursor. */
static int query_resolve_terms(pidx_reader *r, pidx_scratch *s,
                               uint32_t n_terms, double n_docs) {
    px_buf_t *tb = &s->terms_buf;
    s->blk_total = 0;
    s->n_cursors = 0;
    for (uint32_t t = 0; t < n_terms; t++) {
        const char *term = (const char *)(tb->data + s->term_offs[t]);
        term_meta_t meta;
        if (reader_lookup_term(r, term, s->term_lens[t], &meta) != 0)
            return 1; /* AND semantics: missing term -> no hits */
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
        c->inline_term = meta.inline_postings;
        c->inline_df = meta.df;
        c->df = meta.df;
        s->metrics.terms_resolved++;
        if (cursor_load_header(r, c) != 0)
            return 1;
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
    double n_docs = (double)r->doc_count;

    /* tokenize query into views (same tokenizer, no line tracking) */
    uint32_t n_terms = 0;
    int tok_rc = query_tokenize(s, query, &n_terms);
    if (tok_rc != PIDX_OK)
        return tok_rc;
    if (n_terms == 0)
        return PIDX_OK;

    (void)ensure_doc_k(r);
    if (query_resolve_terms(r, s, n_terms, n_docs) != 0)
        return PIDX_OK;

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

    /* Single-term fast path: header-only block skipping. The block
     * bound (idf * block_max_norm) is a true per-block score upper
     * bound, so blocks at or below theta are skipped undecoded. */
    if (s->n_cursors == 1) {
        cursor_t *c = &s->cursors[0];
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
                s->metrics.docs_scored++;
                /* bm25_score(idf, tf, dl, avg) with the per-doc K table:
                 * same expression, one division per doc amortized away. */
                double f = (double)c->tfs[i];
                double sc = c->idf * (f * 2.2) / (f + r->doc_k[docid]);
                pidx_hit hit;
                hit.docid = docid;
                hit.score = (float)sc;
                /* Skip the O(k) worst-scan for hits that cannot enter the
                 * top-k, and recompute theta only when a replacement
                 * actually happened (same rule as the multi-term path).
                 * Theta may lag the true worst hit, which only makes the
                 * block bound more conservative: skipping stays sound. */
                int inserted = 0;
                if (n_hits >= k && (double)hit.score <= theta) {
                    /* ties lose by ascending docid traversal */
                } else if (n_hits < k) {
                    s->hits[n_hits++] = hit;
                    inserted = 1;
                } else {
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
        if (n_hits) /* s->hits is NULL when nothing was offered */
        if (n_hits)
            memcpy(out, s->hits, n_hits * sizeof *out);
        *n_out = n_hits;
        return PIDX_OK;
    }

    /* Multi-term AND, driven by the rarest term (roadmap item A2).
     *
     * The docid-merge walked the union of the lists: every step rescanned all
     * cursors for the minimum and then revisited them to seek and score,
     * which measured 72 ns per decoded posting against 6.6 ns on the
     * single-term path. Driving from the rarest list touches each of its
     * postings exactly once, in order, and advances the others only far
     * enough to answer membership -- at most one posting each per drive doc,
     * with whole blocks skipped by header when the target lies past them.
     *
     * Visit order stays ascending by docid, so the docid tie-break and every
     * stored result are unchanged; scores are summed in cursor order, so the
     * float result is bit-identical to the exhaustive reference scan.
     *
     * No suffix/block bound here: the driver is the rarest list, so the scan
     * ends exactly when the candidate supply ends. A per-block suffix bound
     * measured as a net cost on this path (~8% slower AND medians) and was
     * removed, the same way the WAND pivot was. */
    {
        uint32_t driver = 0;
        for (uint32_t ci = 1; ci < s->n_cursors; ci++)
            if (s->cursors[ci].df < s->cursors[driver].df)
                driver = ci;
        cursor_t *dc = &s->cursors[driver];
        int stop = 0;
        while (!stop && dc->active) {
            if (cursor_decode(r, dc) != 0)
                break;
            for (uint32_t i = 0; i < dc->n; i++) {
                uint32_t cand = dc->docs[i];
                if (reader_is_deleted(r, cand))
                    continue;
                /* Membership in every other list, cheapest test first:
                 * a cursor already positioned past cand fails without a
                 * seek; behind means advance (header skips whole blocks). */
                int all = 1;
                for (uint32_t ci = 0; ci < s->n_cursors; ci++) {
                    if (ci == driver)
                        continue;
                    cursor_t *c = &s->cursors[ci];
                    if (!c->active) {
                        all = 0;
                        stop = 1; /* AND impossible from here on */
                        break;
                    }
                    if (!c->decoded || c->pos >= c->n ||
                        c->docs[c->pos] < cand)
                        cursor_seek_to(r, c, cand);
                    if (!c->active || !c->decoded || c->pos >= c->n ||
                        c->docs[c->pos] != cand) {
                        all = 0;
                        break;
                    }
                }
                if (!all)
                    continue;
                double cand_k = r->doc_k[cand];
                double score = 0.0;
                for (uint32_t ci = 0; ci < s->n_cursors; ci++) {
                    cursor_t *c = &s->cursors[ci];
                    /* the driver walks its block by index i; every other
                     * cursor sits exactly on cand */
                    uint32_t tf = ci == driver ? c->tfs[i] : c->tfs[c->pos];
                    score += bm25_with_k(c->idf, tf, cand_k);
                }
                s->metrics.docs_scored++;
                pidx_hit hit;
                hit.docid = cand;
                hit.score = (float)score;
                int inserted = 0;
                if (n_hits >= k && (double)hit.score <= theta) {
                    /* cannot displace the current worst; ties lose by
                     * ascending docid traversal, which this order keeps */
                } else if (n_hits < k) {
                    s->hits[n_hits++] = hit;
                    inserted = 1;
                } else {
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
                    pidx_hit worst = s->hits[0];
                    for (uint32_t x = 1; x < n_hits; x++)
                        if (hit_worse(&s->hits[x], &worst))
                            worst = s->hits[x];
                    theta = (double)worst.score;
                }
            }
            cursor_advance_block(r, dc);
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
    if (n_hits) /* s->hits is NULL when nothing was offered */
        if (n_hits)
            memcpy(out, s->hits, n_hits * sizeof *out);
    *n_out = n_hits;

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
    if (meta->inline_postings) {
        if (inline_scan(r, meta, NULL, NULL, NULL, docid, seqs_out,
                        lines_out, cap, n_out) != 0)
            return -1;
        return *n_out ? 1 : 0;
    }
    uint64_t off = meta->post_off;
    uint64_t end = meta->post_off + meta->post_len;
    uint64_t occ_pos = meta->occ_base; /* this term's POSI start */
    uint32_t blk_idx = 0;
    while (off + PX_POST_HDR <= end) {
        const uint8_t *hdr = r->base + off;
        uint32_t n = 0, entry_len = 0, occ_len = 0, first = 0, last = 0;
        post_hdr_read(r, off, blk_idx, meta->df, &n, &entry_len, &occ_len,
                      &first, &last);
        blk_idx++;
        const uint8_t *p = hdr + PX_POST_HDR;
        const uint8_t *pend =
            r->base + r->posi_off + occ_pos + occ_len; /* occ block */
        if (docid >= first && docid <= last) {
            const uint8_t *ep = p;
            const uint8_t *eend = p + entry_len;
            uint32_t gaps[PX_POST_BLOCK];
            uint32_t tfs_tmp[PX_POST_BLOCK];
            size_t used = unpack_for(ep, eend, n ? n - 1 : 0, gaps);
            if (!used)
                return -1;
            ep += used;
            if (!unpack_for(ep, eend, n, tfs_tmp))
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
                total_occ += tfs_tmp[i2] < PX_OCC_STORE_CAP
                                 ? tfs_tmp[i2]
                                 : PX_OCC_STORE_CAP;
            uint32_t *seqd = (uint32_t *)malloc(
                (total_occ ? total_occ : 1) * sizeof(uint32_t));
            if (!seqd)
                return -1;
            const uint8_t *op = r->base + r->posi_off + occ_pos;
            const uint8_t *oend = pend;
            /* v6: POSI carries sequence deltas only; lines come from LIDX */
            if (!unpack_for(op, oend, total_occ, seqd)) {
                free(seqd);
                return -1;
            }
            uint32_t base_idx = 0;
            for (int eidx = 0; eidx < target; eidx++)
                base_idx += tfs_tmp[eidx] < PX_OCC_STORE_CAP
                                ? tfs_tmp[eidx]
                                : PX_OCC_STORE_CAP;
            uint32_t n_pos = tfs_tmp[target] < PX_OCC_STORE_CAP
                                 ? tfs_tmp[target]
                                 : PX_OCC_STORE_CAP;
            uint64_t seq = 0;
            for (uint32_t x = 0; x < n_pos; x++) {
                seq += seqd[base_idx + x];
                if (seqs_out && *n_out < cap)
                    seqs_out[*n_out] = (uint32_t)seq;
                if (lines_out && *n_out < cap)
                    lines_out[*n_out] =
                        reader_line_for_seq(r, docid, (uint32_t)seq);
                (*n_out)++;
            }
            free(seqd);
            return 1;
        }
        off += PX_POST_HDR + entry_len;
        occ_pos += occ_len;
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

/* Diagnostic: expose one term's posting-block directory (docid range and
 * stored max score-norm per block). Harnesses use it to compute pruning
 * headroom without decoding postings; the serving path reads the same
 * fields from block headers directly. */
int pidx_term_blocks(pidx_reader *r, const char *term, pidx_block_info *out,
                     uint32_t cap, uint32_t *n_out) {
    if (!r || !term || !out || !n_out)
        return PIDX_ERR_ARG;
    *n_out = 0;
    term_meta_t meta;
    if (reader_lookup_term(r, term, (uint32_t)strlen(term), &meta) != 0)
        return 1; /* absent term */
    if (meta.inline_postings) {
        /* Inline terms live in the inline stream: report one pseudo block
         * spanning the term's postings with no stored bound. */
        if (cap < 1)
            return PIDX_ERR_NOMEM;
        uint32_t *docs = (uint32_t *)malloc(sizeof(uint32_t) * (meta.df ? meta.df : 1));
        uint32_t *tfs = (uint32_t *)malloc(sizeof(uint32_t) * (meta.df ? meta.df : 1));
        if (!docs || !tfs) {
            free(docs);
            free(tfs);
            return PIDX_ERR_NOMEM;
        }
        int rc = inline_scan(r, &meta, docs, tfs, NULL, UINT32_MAX, NULL, NULL,
                             0, NULL);
        if (rc == 0) {
            out[0].first_doc = meta.df ? docs[0] : 0;
            out[0].last_doc = meta.df ? docs[meta.df - 1] : 0;
            out[0].max_norm = 0.0f;
            *n_out = 1;
        }
        free(docs);
        free(tfs);
        return rc == 0 ? PIDX_OK : PIDX_ERR_FORMAT;
    }
    uint32_t nb = 0;
    uint64_t off = meta.post_off;
    uint64_t end = meta.post_off + meta.post_len;
    while (off + PX_POST_HDR <= end) {
        const uint8_t *p = r->base + off;
        if (nb < cap) {
            uint32_t bits = px_get_u32le(p + 8);
            memcpy(&out[nb].max_norm, &bits, 4);
            out[nb].first_doc = px_get_u32le(p + 0);
            out[nb].last_doc = px_get_u32le(p + 4);
        }
        uint32_t payload_len = px_get_u16le(p + 12);
        nb++;
        off += PX_POST_HDR + payload_len;
    }
    *n_out = nb;
    return nb > cap ? PIDX_ERR_NOMEM : PIDX_OK;
}

/* Byte model of one packed stream, mirroring pack_for's own layout:
 * varint minimum, one width byte, ceil(n*width/8) packed bytes, varint
 * exception count, then (varint index delta, varint value) per exception.
 * Any alternative encoding is compared against *this*, not against an
 * assumed bitmap: an earlier version of this probe assumed 32-bit escapes
 * and therefore "proved" that exception coding was worse when the encoder
 * had been doing it all along. The caller cross-checks the model against the
 * bytes actually consumed and reports a model mismatch, so the same mistake
 * cannot hide again. */
static uint64_t pfd_model_bits(const uint32_t *v, uint32_t n, uint32_t width) {
    uint32_t mn = n ? v[0] : 0;
    for (uint32_t i = 1; i < n; i++)
        if (v[i] < mn)
            mn = v[i];
    uint64_t bits = 0;
    uint8_t vb[10];
    bits += 8u * px_varint_put(vb, mn);
    bits += 8; /* width byte */
    bits += (uint64_t)for_packed_len(n, (uint8_t)width) * 8;
    uint64_t mask = width >= 32 ? UINT32_MAX : ((width == 0) ? 0 : ((1ULL << width) - 1ULL));
    uint64_t nexc = 0;
    uint64_t exc_bits = 0;
    uint32_t prev_idx = 0;
    int have_prev = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint64_t d = (uint64_t)v[i] - mn;
        if (d > mask) {
            uint32_t idx_delta = have_prev ? (i - prev_idx - 1) : i;
            exc_bits += 8u * px_varint_put(vb, idx_delta);
            exc_bits += 8u * px_varint_put(vb, d);
            prev_idx = i;
            have_prev = 1;
            nexc++;
        }
    }
    (void)nexc;
    bits += 8u * px_varint_put(vb, exc_bits ? (uint64_t)nexc : 0);
    bits += exc_bits;
    return bits;
}

/* Best-model cost for a block: pick the width minimising the same layout. */
static uint64_t pfd_best_bits(const uint32_t *v, uint32_t n, uint32_t *width_out,
                              int *model_gap_ok, uint64_t actual_bits) {
    uint32_t mn = n ? v[0] : 0, mx = mn;
    for (uint32_t i = 1; i < n; i++) {
        if (v[i] < mn)
            mn = v[i];
        if (v[i] > mx)
            mx = v[i];
    }
    uint32_t range = mx - mn;
    uint32_t max_w = range ? (uint32_t)(32 - __builtin_clz(range)) : 0;
    uint64_t best = UINT64_MAX;
    uint32_t best_w = 0;
    int best_ok = 0;
    for (uint32_t w = 0; w <= max_w; w++) {
        uint64_t cost = pfd_model_bits(v, n, w);
        /* The width the encoder would have chosen is the one that reproduces
         * the bytes actually consumed. */
        if (cost == actual_bits) {
            best_ok = 1;
            if (cost < best) {
                best = cost;
                best_w = w;
            }
        } else if (cost < best) {
            best = cost;
            best_w = w;
        }
    }
    if (width_out)
        *width_out = best_w;
    if (model_gap_ok)
        *model_gap_ok = best_ok;
    return best;
}

int pidx_for_headroom(const char *path, uint64_t *blocks, uint64_t *cur_gap_bits,
                      uint64_t *pfd_gap_bits, uint64_t *cur_tf_bits,
                      uint64_t *pfd_tf_bits, uint64_t *model_hits,
                      uint64_t *model_misses) {
    if (!path || !blocks || !cur_gap_bits || !pfd_gap_bits || !cur_tf_bits ||
        !pfd_tf_bits || !model_hits || !model_misses)
        return PIDX_ERR_ARG;
    int err = 0;
    pidx_reader *r = pidx_open(path, 0, &err);
    if (!r)
        return err ? err : PIDX_ERR_IO;
    if (ensure_term_index(r) != 0) {
        pidx_close(r);
        return PIDX_ERR_FORMAT;
    }
    *blocks = 0;
    *cur_gap_bits = *pfd_gap_bits = 0;
    *cur_tf_bits = *pfd_tf_bits = 0;
    *model_hits = *model_misses = 0;
    char term_buf[PX_TERM_MAX + 1];
    uint32_t gaps[PX_POST_BLOCK];
    uint32_t tfs[PX_POST_BLOCK];
    int rc = PIDX_OK;
    for (uint32_t bi = 0; bi < r->n_blocks && rc == PIDX_OK; bi++) {
        uint64_t boff = r->block_offs[bi];
        uint32_t first_len = px_get_u32le(r->base + boff);
        uint32_t n_entries = px_get_u32le(r->base + boff + 4 + first_len);
        for (uint32_t x = 0; x < n_entries; x++) {
            term_meta_t meta;
            uint32_t tlen = 0;
            if (decode_term_block_entry(r, (uint32_t)boff, x, term_buf, &tlen,
                                        &meta) != 0) {
                rc = PIDX_ERR_FORMAT;
                break;
            }
            if (meta.inline_postings)
                continue;
            uint64_t off = meta.post_off, end = meta.post_off + meta.post_len;
            uint32_t bidx = 0;
            while (off + PX_POST_HDR <= end) {
                const uint8_t *p = r->base + off;
                uint32_t n = 0, entry_len = 0, occ_u = 0, first = 0, last_u = 0;
                post_hdr_read(r, off, bidx++, meta.df, &n, &entry_len, &occ_u,
                              &first, &last_u);
                const uint8_t *ep = p + PX_POST_HDR;
                const uint8_t *eend = ep + entry_len;
                size_t u1 = unpack_for(ep, eend, n ? n - 1 : 0, gaps);
                size_t u2 = u1 ? unpack_for(ep + u1, eend, n, tfs) : 0;
                if (!u1 || !u2) {
                    rc = PIDX_ERR_FORMAT;
                    break;
                }
                *cur_gap_bits += (uint64_t)u1 * 8;
                *cur_tf_bits += (uint64_t)u2 * 8;
                {
                    int model_ok = 0;
                    (void)pfd_best_bits(gaps, n ? n - 1 : 0, NULL, &model_ok,
                                        (uint64_t)u1 * 8);
                    if (model_ok)
                        (*model_hits)++;
                    else
                        (*model_misses)++;
                    (void)pfd_best_bits(tfs, n, NULL, &model_ok,
                                        (uint64_t)u2 * 8);
                    if (model_ok)
                        (*model_hits)++;
                    else
                        (*model_misses)++;
                }
                *pfd_gap_bits += pfd_best_bits(gaps, n ? n - 1 : 0, NULL, NULL, 0);
                *pfd_tf_bits += pfd_best_bits(tfs, n, NULL, NULL, 0);
                (*blocks)++;
                off += PX_POST_HDR + entry_len;
            }
        }
    }
    pidx_close(r);
    return rc;
}

/* Diagnostic: histogram of the FOR bit widths actually chosen, gaps and tfs
 * counted separately. This says which specialisations a decoder would hit. */
static void for_width_hist(const uint8_t *p, uint32_t *hist, uint32_t base) {
    uint64_t mn = 0;
    size_t used = px_varint_get(p, p + 16, &mn);
    (void)mn;
    if (!used)
        return;
    uint32_t w = p[used];
    if (w < 16)
        hist[base + w]++;
}

int pidx_for_widths(const char *path, uint32_t *gap_hist, uint32_t *tf_hist) {
    if (!path || !gap_hist || !tf_hist)
        return PIDX_ERR_ARG;
    memset(gap_hist, 0, 16 * sizeof(uint32_t));
    memset(tf_hist, 0, 16 * sizeof(uint32_t));
    int err = 0;
    pidx_reader *r = pidx_open(path, 0, &err);
    if (!r)
        return err ? err : PIDX_ERR_IO;
    if (ensure_term_index(r) != 0) {
        pidx_close(r);
        return PIDX_ERR_FORMAT;
    }
    char term_buf[PX_TERM_MAX + 1];
    int rc = PIDX_OK;
    for (uint32_t bi = 0; bi < r->n_blocks && rc == PIDX_OK; bi++) {
        uint64_t boff = r->block_offs[bi];
        uint32_t first_len = px_get_u32le(r->base + boff);
        uint32_t n_entries = px_get_u32le(r->base + boff + 4 + first_len);
        for (uint32_t x = 0; x < n_entries; x++) {
            term_meta_t meta;
            uint32_t tlen = 0;
            if (decode_term_block_entry(r, (uint32_t)boff, x, term_buf, &tlen,
                                        &meta) != 0) {
                rc = PIDX_ERR_FORMAT;
                break;
            }
            if (meta.inline_postings)
                continue;
            uint64_t off = meta.post_off, end = meta.post_off + meta.post_len;
            uint32_t bidx = 0;
            while (off + PX_POST_HDR <= end) {
                const uint8_t *p = r->base + off;
                uint32_t n = 0, entry_len = 0, occ_u = 0, first = 0, last_u = 0;
                post_hdr_read(r, off, bidx++, meta.df, &n, &entry_len, &occ_u,
                              &first, &last_u);
                const uint8_t *ep = p + PX_POST_HDR;
                const uint8_t *eend = ep + entry_len;
                uint32_t gaps[PX_POST_BLOCK];
                uint32_t tfs[PX_POST_BLOCK];
                size_t u1 = unpack_for(ep, eend, n ? n - 1 : 0, gaps);
                size_t u2 = u1 ? unpack_for(ep + u1, eend, n, tfs) : 0;
                if (!u1 || !u2) {
                    rc = PIDX_ERR_FORMAT;
                    break;
                }
                for_width_hist(ep, gap_hist, 0);
                for_width_hist(ep + u1, tf_hist, 0);
                off += PX_POST_HDR + entry_len;
            }
        }
    }
    pidx_close(r);
    return rc;
}

/* Diagnostic: what an Elias-Fano style docid directory would cost against the
 * gap streams the format uses today.
 *
 * EF encodes a term's sorted docids with fixed low bits plus a unary high
 * part: df*l bits of low bits and (df + sum(docid >> l)) bits of unary, where
 * l = floor(log2(N/df)). Random access needs a pointer per posting block, so
 * each block adds 32 bits for its unary offset (the low bits are at a fixed
 * stride). The gap cost is what the blocks actually spend, so this compares
 * shipped bytes with a modelled alternative rather than an assumption. */
int pidx_ef_headroom(const char *path, uint64_t *cur_gap_bits,
                     uint64_t *ef_bits, uint64_t *ef_pointer_bits,
                     uint64_t *terms, uint64_t *block_count) {
    if (!path || !cur_gap_bits || !ef_bits || !ef_pointer_bits || !terms ||
        !block_count)
        return PIDX_ERR_ARG;
    int err = 0;
    pidx_reader *r = pidx_open(path, 0, &err);
    if (!r)
        return err ? err : PIDX_ERR_IO;
    if (ensure_term_index(r) != 0) {
        pidx_close(r);
        return PIDX_ERR_FORMAT;
    }
    *cur_gap_bits = *ef_bits = *ef_pointer_bits = 0;
    *terms = *block_count = 0;
    uint64_t n_docs = r->doc_count;
    uint32_t *gaps = (uint32_t *)malloc(sizeof(uint32_t) * PX_POST_BLOCK);
    char term_buf[PX_TERM_MAX + 1];
    int rc = PIDX_OK;
    for (uint32_t bi = 0; bi < r->n_blocks && rc == PIDX_OK; bi++) {
        uint64_t boff = r->block_offs[bi];
        uint32_t first_len = px_get_u32le(r->base + boff);
        uint32_t n_entries = px_get_u32le(r->base + boff + 4 + first_len);
        for (uint32_t x = 0; x < n_entries; x++) {
            term_meta_t meta;
            uint32_t tlen = 0;
            if (decode_term_block_entry(r, (uint32_t)boff, x, term_buf, &tlen,
                                        &meta) != 0) {
                rc = PIDX_ERR_FORMAT;
                break;
            }
            if (meta.inline_postings || meta.df == 0)
                continue;
            (*terms)++;
            /* current gap bytes and the EF model for this term */
            uint64_t cur_bits = 0;
            uint64_t max_doc = 0;
            uint64_t df_seen = 0;
            uint64_t off = meta.post_off, end = meta.post_off + meta.post_len;
            uint32_t bidx = 0;
            while (off + PX_POST_HDR <= end) {
                const uint8_t *p = r->base + off;
                uint32_t n = 0, entry_len = 0, occ_u = 0, first = 0, last_u = 0;
                post_hdr_read(r, off, bidx++, meta.df, &n, &entry_len, &occ_u,
                              &first, &last_u);
                const uint8_t *ep = p + PX_POST_HDR;
                const uint8_t *eend = ep + entry_len;
                size_t u1 = unpack_for(ep, eend, n ? n - 1 : 0, gaps);
                if (!u1) {
                    rc = PIDX_ERR_FORMAT;
                    break;
                }
                cur_bits += (uint64_t)u1 * 8;
                (*block_count)++;
                uint32_t doc = first;
                for (uint32_t i = 0; i < n; i++) {
                    if (i)
                        doc += gaps[i - 1];
                    if ((uint64_t)doc > max_doc)
                        max_doc = (uint64_t)doc;
                    df_seen++;
                }
                off += PX_POST_HDR + entry_len;
            }
            if (rc != PIDX_OK)
                break;
            uint64_t l = 0;
            while ((n_docs >> (l + 1)) >= (uint64_t)meta.df && l < 32)
                l++;
            *cur_gap_bits += cur_bits;
            /* low bits: df*l; unary high stream: h_last + df bits, because the
             * high parts are delta-coded with a terminal one per value. */
            *ef_bits += (uint64_t)meta.df * l + (max_doc >> l) + df_seen;
            *ef_pointer_bits += 32ull * ((meta.df + PX_POST_BLOCK - 1) /
                                         PX_POST_BLOCK);
        }
    }
    free(gaps);
    pidx_close(r);
    return rc;
}

/* Information-theoretic accounting for one built index. Every number is
 * derived from the shipped artifact, so the cost model cannot drift from
 * the encoder: sections give the bytes actually spent, the term directory
 * gives df per term, and the packed postings give tf and occurrence counts.
 *
 * Ideal bits are computed from the data's own combinatorics:
 *   docid  log2 C(N, df)            a doc set is one of C(N, df) choices
 *   tf     df * H(tf | term)        empirical entropy per term
 *   occ    sum log2 C(L, k)         k stored occurrences among L doc tokens
 * The occurrence bound prices one position per occurrence; the format
 * currently stores a token sequence *and* a line number per occurrence. */
static double log2_choose(uint64_t n, uint64_t k) {
    if (k > n)
        return 0.0;
    double v = lgamma((double)n + 1.0) - lgamma((double)k + 1.0) -
               lgamma((double)(n - k) + 1.0);
    return v / log(2.0);
}

int pidx_cost_model(const char *path, pidx_cost_model_t *out) {
    if (!path || !out)
        return PIDX_ERR_ARG;
    memset(out, 0, sizeof *out);
    int err = 0;
    pidx_reader *r = pidx_open(path, 0, &err);
    if (!r)
        return err ? err : PIDX_ERR_IO;
    int rc = PIDX_OK;
    uint64_t n_docs = r->doc_count;
    if (ensure_term_index(r) != 0 || ensure_doc_k(r) != 0) {
        rc = PIDX_ERR_FORMAT;
        goto done;
    }
    {
        static const char *names[] = {"STRN", "DOCS", "POST",  "POSI",
                                      "LIDX", "TERM"};
        uint64_t *slots[] = {&out->strn_bytes, &out->docs_bytes, &out->post_bytes,
                             &out->posi_bytes, &out->lidx_bytes,
                             &out->term_bytes};
        for (int i = 0; i < 6; i++) {
            const px_section_t *sec = reader_section(r, names[i]);
            if (sec)
                *slots[i] = sec->len;
        }
    }
    uint32_t *tf_hist = (uint32_t *)calloc(4096, sizeof(uint32_t));
    uint32_t *docs = (uint32_t *)malloc(sizeof(uint32_t) * PX_POST_BLOCK);
    uint32_t *tfs = (uint32_t *)malloc(sizeof(uint32_t) * PX_POST_BLOCK);
    uint32_t *noccs = (uint32_t *)malloc(sizeof(uint32_t) * PX_POST_BLOCK);
    char term_buf[PX_TERM_MAX + 1];
    if (!tf_hist || !docs || !tfs || !noccs) {
        rc = PIDX_ERR_NOMEM;
        goto done_free;
    }
    for (uint32_t bi = 0; bi < r->n_blocks && rc == PIDX_OK; bi++) {
        uint64_t boff = r->block_offs[bi];
        uint32_t first_len = px_get_u32le(r->base + boff);
        uint32_t n_entries = px_get_u32le(r->base + boff + 4 + first_len);
        for (uint32_t x = 0; x < n_entries; x++) {
            term_meta_t meta;
            uint32_t tlen = 0;
            if (decode_term_block_entry(r, (uint32_t)boff, x, term_buf, &tlen,
                                        &meta) != 0) {
                rc = PIDX_ERR_FORMAT;
                break;
            }
            out->terms++;
            out->postings += meta.df;
            out->docid_bits += (uint64_t)log2_choose(n_docs, meta.df);
            memset(tf_hist, 0, 4096 * sizeof(uint32_t));
            uint64_t occ_over = 0;
            if (meta.inline_postings) {
                uint32_t got = 0;
                if (inline_scan(r, &meta, docs, tfs, noccs, UINT32_MAX, NULL,
                                NULL, 0, &got) != 0) {
                    rc = PIDX_ERR_FORMAT;
                    break;
                }
                for (uint32_t i = 0; i < got; i++) {
                    tf_hist[tfs[i] < 4096 ? tfs[i] : 4095]++;
                    uint32_t L = r->doc_lens[docs[i]];
                    occ_over += (uint64_t)log2_choose(L, noccs[i]);
                    out->occ_pairs += noccs[i];
                }
            } else {
                uint64_t off = meta.post_off;
                uint64_t end = meta.post_off + meta.post_len;
                uint32_t bidx = 0;
                while (off + PX_POST_HDR <= end) {
                    const uint8_t *p = r->base + off;
                    uint32_t n = 0, entry_len = 0, occ_u = 0, first = 0,
                             last_u = 0;
                    post_hdr_read(r, off, bidx++, meta.df, &n, &entry_len,
                                  &occ_u, &first, &last_u);
                    const uint8_t *ep = p + PX_POST_HDR;
                    const uint8_t *eend = ep + entry_len;
                    uint32_t gaps[PX_POST_BLOCK];
                    /* payload streams in order: gaps, tfs (v5) */
                    size_t u1 = unpack_for(ep, eend, n ? n - 1 : 0, gaps);
                    size_t u2 = u1 ? unpack_for(ep + u1, eend, n, tfs) : 0;
                    if (!u1 || !u2) {
                        rc = PIDX_ERR_FORMAT;
                        break;
                    }
                    uint32_t doc = first;
                    for (uint32_t i = 0; i < n; i++) {
                        if (i)
                            doc += gaps[i - 1];
                        tf_hist[tfs[i] < 4096 ? tfs[i] : 4095]++;
                        uint32_t L = r->doc_lens[doc];
                        uint32_t k_occ = tfs[i] < PX_OCC_STORE_CAP
                                             ? tfs[i]
                                             : PX_OCC_STORE_CAP;
                        occ_over += (uint64_t)log2_choose(L, k_occ);
                        out->occ_pairs += k_occ;
                    }
                    off += PX_POST_HDR + entry_len;
                }
            }
            /* tf entropy for this term */
            double bits = 0.0;
            uint64_t total = 0;
            for (uint32_t i = 0; i < 4096; i++)
                total += tf_hist[i];
            for (uint32_t i = 0; i < 4096; i++) {
                if (!tf_hist[i])
                    continue;
                double p = (double)tf_hist[i] / (double)total;
                bits += -(double)tf_hist[i] * (log(p) / log(2.0));
            }
            out->tf_bits += (uint64_t)bits;
            out->occ_bits += occ_over;
        }
    }
done_free:
    free(tf_hist);
    free(docs);
    free(tfs);
    free(noccs);
done:
    pidx_close(r);
    return rc;
}

/* Diagnostic: split the POST section into per-block headers, gap bytes and
 * tf bytes, so the next encoding decision is priced rather than guessed. */
int pidx_post_breakdown(const char *path, uint64_t *hdr_bytes,
                        uint64_t *gap_bytes, uint64_t *tf_bytes,
                        uint64_t *blocks, uint64_t *max_tf_used) {
    if (!path || !hdr_bytes || !gap_bytes || !tf_bytes || !blocks)
        return PIDX_ERR_ARG;
    int err = 0;
    pidx_reader *r = pidx_open(path, 0, &err);
    if (!r)
        return err ? err : PIDX_ERR_IO;
    if (ensure_term_index(r) != 0) {
        pidx_close(r);
        return PIDX_ERR_FORMAT;
    }
    *hdr_bytes = *gap_bytes = *tf_bytes = *blocks = 0;
    (void)max_tf_used;
    char term_buf[PX_TERM_MAX + 1];
    int rc = PIDX_OK;
    for (uint32_t bi = 0; bi < r->n_blocks && rc == PIDX_OK; bi++) {
        uint64_t boff = r->block_offs[bi];
        uint32_t first_len = px_get_u32le(r->base + boff);
        uint32_t n_entries = px_get_u32le(r->base + boff + 4 + first_len);
        for (uint32_t x = 0; x < n_entries; x++) {
            term_meta_t meta;
            uint32_t tlen = 0;
            if (decode_term_block_entry(r, (uint32_t)boff, x, term_buf, &tlen,
                                        &meta) != 0) {
                rc = PIDX_ERR_FORMAT;
                break;
            }
            if (meta.inline_postings)
                continue;
            uint64_t off = meta.post_off, end = meta.post_off + meta.post_len;
            uint32_t bidx = 0;
            while (off + PX_POST_HDR <= end) {
                const uint8_t *p = r->base + off;
                uint32_t n = 0, entry_len = 0, occ_len_unused = 0;
                uint32_t first_unused = 0, last_unused = 0;
                post_hdr_read(r, off, bidx++, meta.df, &n, &entry_len,
                              &occ_len_unused, &first_unused, &last_unused);
                const uint8_t *ep = p + PX_POST_HDR;
                const uint8_t *eend = ep + entry_len;
                uint32_t gaps[PX_POST_BLOCK];
                uint32_t tfs[PX_POST_BLOCK];
                size_t u1 = unpack_for(ep, eend, n ? n - 1 : 0, gaps);
                size_t u2 = u1 ? unpack_for(ep + u1, eend, n, tfs) : 0;
                if (!u1 || !u2) {
                    rc = PIDX_ERR_FORMAT;
                    break;
                }
                *hdr_bytes += PX_POST_HDR;
                *gap_bytes += u1;
                *tf_bytes += u2;
                (*blocks)++;
                off += PX_POST_HDR + entry_len;
            }
        }
    }
    pidx_close(r);
    return rc;
}

/* Exhaustive reference scan: the correctness oracle for the ranked
 * path, never a serving path. It decodes every posting of every
 * resolved term, accumulates the same BM25 sum for each doc that
 * matches all terms (in term order, so a doc's float score is identical
 * to the fast path), and keeps the exact top-k under the same
 * (score desc, docid asc) order.
 *
 * It performs no block skipping, no theta early exit and no cursor
 * seeking, so a pruning defect cannot hide behind a digest agreed with
 * another pruning build -- the failure mode that shipped in v0.20.0.
 * Cost is a full posting scan plus two docid-wide accumulators, which is
 * why callers are expected to be harnesses and tests. */
int pidx_search_reference(pidx_reader *r, pidx_scratch *s, const char *query,
                          uint32_t k, pidx_hit *out, uint32_t *n_out) {
    if (!r || !s || !query || !out || !n_out || k == 0)
        return PIDX_ERR_ARG;
    *n_out = 0;
    pidx_scratch_reset_metrics(s);
    if (r->doc_count == 0 || r->term_count == 0)
        return PIDX_OK;
    uint32_t n_terms = 0;
    int tok_rc = query_tokenize(s, query, &n_terms);
    if (tok_rc != PIDX_OK)
        return tok_rc;
    if (n_terms == 0)
        return PIDX_OK;
    (void)ensure_doc_k(r);
    if (query_resolve_terms(r, s, n_terms, (double)r->doc_count) != 0)
        return PIDX_OK;

    uint64_t nd = r->doc_count;
    double *acc = (double *)calloc((size_t)nd, sizeof *acc);
    uint32_t *match = (uint32_t *)calloc((size_t)nd, sizeof *match);
    if (!acc || !match) {
        free(acc);
        free(match);
        return PIDX_ERR_NOMEM;
    }
    for (uint32_t ci = 0; ci < s->n_cursors; ci++) {
        cursor_t *c = &s->cursors[ci];
        while (c->active) {
            if (cursor_decode(r, c) != 0)
                break;
            for (uint32_t i = 0; i < c->n; i++) {
                uint32_t doc = c->docs[i];
                /* Immutable index: a posting past doc_count would be a
                 * corrupt file, not a ranking input. */
                if ((uint64_t)doc >= nd)
                    continue;
                acc[doc] += bm25_with_k(c->idf, c->tfs[i], r->doc_k[doc]);
                match[doc]++;
            }
            cursor_advance_block(r, c);
        }
    }
    uint32_t n_hits = 0;
    for (uint64_t d = 0; d < nd; d++) {
        if (match[d] != n_terms || reader_is_deleted(r, (uint32_t)d))
            continue;
        pidx_hit hit;
        hit.docid = (uint32_t)d;
        hit.score = (float)acc[d];
        s->metrics.docs_scored++;
        if (topk_offer(s, &n_hits, k, hit) != 0) {
            free(acc);
            free(match);
            return PIDX_ERR_NOMEM;
        }
    }
    topk_sort(s, n_hits);
    if (n_hits)
        memcpy(out, s->hits, (size_t)n_hits * sizeof *out);
    *n_out = n_hits;
    free(acc);
    free(match);
    return PIDX_OK;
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
    c.inline_term = meta.inline_postings;
    c.inline_df = meta.df;
    c.df = meta.df;
    c.meta_post_off = meta.post_off;
    c.meta_post_len = meta.post_len;
    c.ordinal = meta.ordinal;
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
    if (n_hits) /* s->hits is NULL when nothing was offered */
        if (n_hits)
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
    c.inline_term = metas[0].inline_postings;
    c.inline_df = metas[0].df;
    c.df = metas[0].df; /* block path derives its count from df */
    c.meta_post_off = metas[0].post_off;
    c.meta_post_len = metas[0].post_len;
    c.ordinal = metas[0].ordinal;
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
    if (n_hits) /* s->hits is NULL when nothing was offered */
        if (n_hits)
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
    uint64_t occ_base;
} merged_term_t;

typedef struct {
    px_writer_t *w;
    const uint32_t *doc_lens; /* final corpus, indexed by global docid */
    double *doc_k;            /* per-doc BM25 K, built once per merge */
    double avg_len;
    int err;
    px_buf_t *posi; /* occurrences sink (separate POSI section) */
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
    uint32_t added; /* postings added for the current term (post-tombstone) */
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
        (void)noccs;
        (void)lined;
        if (pack_for(gaps, ctx->n ? ctx->n - 1 : 0, &block) != 0 ||
            pack_for(ctx->tfs, ctx->n, &block) != 0 ||
            pack_for(seqd, ctx->n_lines_total, &occbuf) != 0)
            ctx->err = 1;
    }
    if (!ctx->err) {
        uint8_t hdr[PX_POST_HDR];
        uint32_t norm_bits;
        (void)block_max_tf;
        memcpy(&norm_bits, &block_max_norm, 4);
        px_put_u32le(hdr + 0, ctx->docs[0]);
        px_put_u32le(hdr + 4, ctx->docs[ctx->n - 1]);
        px_put_u32le(hdr + 8, norm_bits);
        px_put_u16le(hdr + 12, (uint16_t)block.len);
        px_put_u16le(hdr + 14, (uint16_t)occbuf.len);
        if (px_writer_write(ctx->w, hdr, sizeof hdr) != 0 ||
            px_writer_write(ctx->w, block.data, block.len) != 0)
            ctx->err = 1;
        if (!ctx->err && occbuf.len && ctx->posi &&
            px_buf_push(ctx->posi, occbuf.data, occbuf.len) != 0)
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
    ctx->added++;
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
    if (meta->inline_postings) {
        const uint8_t *p = r->base + meta->post_off;
        const uint8_t *pend = p + meta->post_len;
        uint32_t doc = 0;
        uint32_t seqs_tmp2[PX_OCC_STORE_CAP], lines_tmp2[PX_OCC_STORE_CAP];
        for (uint32_t i = 0; i < meta->df; i++) {
            uint64_t d = 0, tf = 0;
            size_t used;
            used = px_varint_get(p, pend, &d);
            if (!used)
                return -1;
            p += used;
            doc += (uint32_t)d;
            used = px_varint_get(p, pend, &tf);
            if (!used)
                return -1;
            p += used;
            /* v5+: occurrence count is min(tf, PX_OCC_STORE_CAP) */
            uint64_t nocc = tf < PX_OCC_STORE_CAP ? tf : PX_OCC_STORE_CAP;
            uint64_t seq = 0;
            uint32_t kept = 0;
            for (uint64_t k = 0; k < nocc; k++) {
                uint64_t a = 0;
                used = px_varint_get(p, pend, &a);
                if (!used)
                    return -1;
                p += used;
                seq += a;
                if (kept < PX_OCC_STORE_CAP) {
                    seqs_tmp2[kept] = (uint32_t)seq;
                    lines_tmp2[kept] = 0; /* v6: lines live in LIDX */
                    kept++;
                }
            }
            if (merge_add_posting(ctx, doc, (uint32_t)tf, seqs_tmp2,
                                  lines_tmp2, kept) != 0)
                return -1;
        }
        return 0;
    }
    uint64_t off = meta->post_off;
    uint64_t end = meta->post_off + meta->post_len;
    uint32_t lines_tmp[PX_MAX_POS];
    uint32_t seqs_tmp[PX_MAX_POS];
    uint64_t occ_pos = meta->occ_base;
    uint32_t blk_idx = 0;
    while (off + PX_POST_HDR <= end) {
        const uint8_t *hdr = r->base + off;
        uint32_t n = 0, entry_len = 0, occ_len = 0, first = 0, last_u = 0;
        post_hdr_read(r, off, blk_idx++, meta->df, &n, &entry_len, &occ_len,
                      &first, &last_u);
        uint32_t payload_len = entry_len; /* POST holds entries only */
        const uint8_t *ep = hdr + PX_POST_HDR;
        const uint8_t *eend = ep + entry_len;
        uint32_t gaps[PX_POST_BLOCK];
        uint32_t tfs4[PX_POST_BLOCK];
        size_t used = unpack_for(ep, eend, n ? n - 1 : 0, gaps);
        if (!used)
            return -1;
        ep += used;
        if (!unpack_for(ep, eend, n, tfs4))
            return -1;
        uint32_t total_occ = 0;
        for (uint32_t i2 = 0; i2 < n; i2++)
            total_occ += tfs4[i2] < PX_OCC_STORE_CAP ? tfs4[i2]
                                                    : PX_OCC_STORE_CAP;
        uint32_t *seqd = (uint32_t *)malloc(
            (total_occ ? total_occ : 1) * sizeof(uint32_t));
        if (!seqd)
            return -1;
        const uint8_t *op = r->base + r->posi_off + occ_pos;
        const uint8_t *oend = op + occ_len;
        /* v6: sequence deltas only */
        if (!unpack_for(op, oend, total_occ, seqd)) {
            free(seqd);
            return -1;
        }
        uint32_t docv = first;
        uint32_t base_idx = 0;
        int bad = 0;
        for (uint32_t i2 = 0; i2 < n && !bad; i2++) {
            if (i2 > 0)
                docv += gaps[i2 - 1];
            uint64_t seq = 0;
            uint32_t kept = 0;
            uint32_t nocc_i = tfs4[i2] < PX_OCC_STORE_CAP ? tfs4[i2]
                                                        : PX_OCC_STORE_CAP;
            for (uint32_t x = 0; x < nocc_i; x++) {
                seq += seqd[base_idx + x];
                if (kept < PX_OCC_STORE_CAP) {
                    seqs_tmp[kept] = (uint32_t)seq;
                    /* merge re-encodes sequences only; lines come from the
                     * LIDX slices it copies verbatim */
                    lines_tmp[kept] = 0;
                    kept++;
                }
            }
            base_idx += nocc_i;
            if (merge_add_posting(ctx, docv, tfs4[i2], seqs_tmp, lines_tmp,
                                  kept) != 0)
                bad = 1;
        }
        free(seqd);
        if (bad)
            return -1;
        off += PX_POST_HDR + payload_len;
        occ_pos += occ_len; /* next block's POSI follows this block's */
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
    px_buf_t posibuf = {0};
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
    ctx.posi = &posibuf;

    px_section_t secs[8];
    uint32_t n_secs = 0;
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
        mt->occ_base = posibuf.len;
        ctx.n = 0;
        ctx.n_lines_total = 0;
        ctx.added = 0;
        /* all segments carrying this term, in docid order */
        for (uint32_t oi = 0; oi < n_segments; oi++) {
            if (iters[oi].done)
                continue;
            if (iters[oi].term_len == blen &&
                memcmp(iters[oi].term, bterm, blen) == 0) {
                if (merge_feed_term(&ctx, iters[oi].r, &iters[oi].meta) != 0)
                    goto done;
                term_iter_advance(&iters[oi]);
            }
        }
        if (merge_flush_block(&ctx) != 0)
            goto done;
        /* df must count postings actually written: tombstoned docs are
           compacted away, so the input df sum overstates the output and
           readers (which derive block counts from df) would desync. */
        mt->df = ctx.added;
        mt->post_len = px_writer_tell(&w) - mt->post_off;
    }
    secs[n_secs].len = px_writer_tell(&w) - post_start;
    n_secs++;
    if (px_writer_align8(&w) != 0)
        goto done;
    secs[n_secs].offset = px_writer_tell(&w);
    memcpy(secs[n_secs].fourcc, "POSI", 4);
    secs[n_secs].len = posibuf.len;
    if (px_writer_write(&w, posibuf.data, posibuf.len) != 0)
        goto done;
    n_secs++;
    /* LIDX: copy each doc's line transitions, in output docid order. */
    if (px_writer_align8(&w) != 0)
        goto done;
    secs[n_secs].offset = px_writer_tell(&w);
    memcpy(secs[n_secs].fourcc, "LIDX", 4);
    {
        uint64_t *off = (uint64_t *)calloc(total_docs + 1, sizeof(uint64_t));
        if (!off)
            goto done;
        uint64_t acc = 0;
        uint32_t di = 0;
        int lidx_bad = 0;
        for (uint32_t oi = 0; oi < n_segments && !lidx_bad; oi++) {
            pidx_reader *r = readers[order[oi]];
            const px_section_t *ls = reader_section(r, "LIDX");
            for (uint64_t d = 0; d < r->doc_count; d++) {
                off[di++] = acc;
                if (!ls) {
                    /* source predates v6: derive nothing, one line */
                    continue;
                }
                uint64_t o0 = (uint64_t)px_get_u32le(r->base + ls->offset +
                                                     4 * d);
                uint64_t o1 = (uint64_t)px_get_u32le(r->base + ls->offset +
                                                     4 * (d + 1));
                if (o1 > ls->len || o0 > o1) {
                    lidx_bad = 1;
                    break;
                }
                /* offsets are relative to the payload start */
                acc += o1 - o0;
            }
        }
        off[di] = acc;
        if (lidx_bad) {
            free(off);
            goto done;
        }
        for (uint32_t d = 0; d <= total_docs; d++) {
            uint8_t vb[4];
            px_put_u32le(vb, (uint32_t)off[d]);
            if (px_writer_write(&w, vb, 4) != 0) {
                free(off);
                goto done;
            }
        }
        for (uint32_t oi = 0; oi < n_segments; oi++) {
            pidx_reader *r = readers[order[oi]];
            const px_section_t *ls = reader_section(r, "LIDX");
            if (!ls)
                continue;
            uint64_t payload = ls->offset + 4 * (r->doc_count + 1);
            for (uint64_t d = 0; d < r->doc_count; d++) {
                uint32_t o0 = px_get_u32le(r->base + ls->offset + 4 * d);
                uint32_t o1 = px_get_u32le(r->base + ls->offset + 4 * (d + 1));
                if (o1 > o0 &&
                    px_writer_write(&w, r->base + payload + o0, o1 - o0) != 0) {
                    free(off);
                    goto done;
                }
            }
        }
        free(off);
    }
    secs[n_secs].len = px_writer_tell(&w) - secs[n_secs].offset;
    n_secs++;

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
        /* restart offset table (see builder): u16 per restart */
        uint32_t nrst = (chunk + PX_TERM_RESTART - 1) / PX_TERM_RESTART;
        px_buf_t blkbuf = {0};
        {
            uint8_t zero[2] = {0, 0};
            for (uint32_t r = 0; r < nrst; r++)
                if (px_buf_push(&blkbuf, zero, 2) != 0)
                    goto done;
        }
        uint16_t rst_off[PX_TERM_BLOCK / PX_TERM_RESTART + 1];
        const char *prev = first->term;
        uint32_t prev_len = first->len;
        for (uint32_t x = 0; x < chunk; x++) {
            merged_term_t *mt = &mterms[base + x];
            uint32_t limit = prev_len < mt->len ? prev_len : mt->len;
            uint32_t shared = 0;
            int at_restart = (x % PX_TERM_RESTART) == 0;
            if (at_restart)
                rst_off[x / PX_TERM_RESTART] = (uint16_t)blkbuf.len;
            else
                while (shared < limit && prev[shared] == mt->term[shared])
                    shared++;
            uint8_t eh[2];
            eh[0] = (uint8_t)shared;
            eh[1] = (uint8_t)(mt->len - shared);
            uint8_t fx[16];
            px_put_u32le(fx + 0, (uint32_t)mt->df);
            px_put_u32le(fx + 4, (uint32_t)mt->post_off);
            px_put_u32le(fx + 8, (uint32_t)mt->post_len);
            px_put_u32le(fx + 12, (uint32_t)mt->occ_base);
            if (px_buf_push(&blkbuf, eh, 2) != 0 ||
                px_buf_push(&blkbuf, mt->term + shared, mt->len - shared) != 0 ||
                px_buf_push(&blkbuf, fx, 16) != 0)
                goto done;
            prev = mt->term;
            prev_len = mt->len;
        }
        {
            uint8_t tb[2];
            for (uint32_t r = 0; r < nrst; r++) {
                px_put_u16le(tb, rst_off[r]);
                memcpy(blkbuf.data + r * 2, tb, 2);
            }
            if (px_writer_write(&w, blkbuf.data, blkbuf.len) != 0) {
                px_buf_free(&blkbuf);
                goto done;
            }
            px_buf_free(&blkbuf);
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
    px_buf_free(&posibuf);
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
