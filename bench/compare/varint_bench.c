/* Microbenchmark for the LEB128 codec against the value distribution the index
 * actually produces: docid gaps, term frequencies and occurrence deltas.
 * Deterministic (fixed LCG), so before/after runs are comparable.
 *
 * usage: pidx-varint-bench [iterations]
 */
#define _POSIX_C_SOURCE 200809L
#include "common.h"

#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#define NVALS 65536
static uint8_t buf[NVALS * 10 + 16];
static uint64_t vals[NVALS];
static uint64_t back[NVALS];

static double now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}

static uint64_t s_rng = 0x9e3779b97f4a7c15ULL;
static uint32_t rnd(void) {
    s_rng = s_rng * 6364136223846793005ULL + 1442695040888963407ULL;
    return (uint32_t)(s_rng >> 33);
}

int main(int argc, char **argv) {
    long iters = argc > 1 ? atol(argv[1]) : 200;
    int wide = argc > 2 && argv[2][0] == 'w';
    /* Default: 90% tiny values (gaps, tf, deltas < 128), 9% medium, 1% large --
     * the shape a posting stream actually has. 'wide': what a sparse term's
     * docid deltas look like, where most values need two to four bytes. */
    for (uint32_t i = 0; i < NVALS; i++) {
        uint32_t r = rnd() % 1000;
        uint64_t v;
        if (wide) {
            if (r < 300)
                v = 128 + rnd() % 16000;
            else if (r < 800)
                v = 16000 + rnd() % 2000000;
            else
                v = 2000000ULL + rnd() % 260000000ULL;
        } else if (r < 900) {
            v = 1 + rnd() % 127;
        } else if (r < 990) {
            v = 128 + rnd() % (16384 - 128);
        } else {
            v = 1ULL << (14 + rnd() % 20);
        }
        vals[i] = v;
    }
    size_t total = 0;
    for (uint32_t i = 0; i < NVALS; i++)
        total += px_varint_put(buf + total, vals[i]);
    const uint8_t *end = buf + total;

    double t0 = now_ns();
    uint64_t sink = 0;
    for (long it = 0; it < iters; it++) {
        const uint8_t *p = buf;
        while (p < end) {
            uint64_t v = 0;
            size_t n = px_varint_get(p, end, &v);
            if (!n)
                return 1;
            sink += v;
            p += n;
        }
    }
    double dec_ns = (now_ns() - t0) / (double)iters / (double)NVALS;

    t0 = now_ns();
    for (long it = 0; it < iters; it++) {
        size_t w = 0;
        for (uint32_t i = 0; i < NVALS; i++)
            w += px_varint_put(buf + w, vals[i]);
        sink += w;
    }
    double enc_ns = (now_ns() - t0) / (double)iters / (double)NVALS;

    /* round-trip check: decode must reproduce every value */
    const uint8_t *p = buf;
    uint32_t bad = 0;
    for (uint32_t i = 0; i < NVALS; i++) {
        uint64_t v = 0;
        size_t n = px_varint_get(p, end, &v);
        if (!n || v != vals[i])
            bad++;
        p += n;
    }
    printf("values=%d bytes=%zu avg_bytes=%.2f decode_ns=%.2f encode_ns=%.2f "
           "roundtrip_bad=%u\n",
           NVALS, total, (double)total / (double)NVALS, dec_ns, enc_ns, bad);
    (void)back;
    return bad ? 2 : 0;
}
