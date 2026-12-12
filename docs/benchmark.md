# Benchmark (2026-12-12, v0.1.0)

Host: Intel Xeon E5-2697 v2 @ 2.70 GHz, Linux x86_64, gcc 12.2 `-O3`
(FIL-C used for correctness only; Zig LLVM-built artifacts pass the
same dst suite). Corpus: synthetic, seeded (`bench/bench.c`),
20,000 docs / 69 MB of identifier-like tokens with Zipf-skewed picks
over a 4,096-term vocabulary with snake/camel mix.

| Metric | Value |
| --- | --- |
| Build (20k docs, 69 MB) | 16.4 s |
| Index size | 35.5 MB (~0.51× corpus bytes) |
| Terms | 1,249 views (vocab 4,096 raw → views collide by design) |

Query latency is top-10, 200 iterations averaged, vs a brute-force
`strstr` substring scan over all docs (20 iterations). The brute force
is a floor reference, not a tuned competitor; the honest comparisons
are the speedups and the saturated-df worst case.

| Query | Docs matched | pidx top-10 | Brute scan | Speedup |
| --- | --- | --- | --- | --- |
| `term_99` | 10,902 | 1,678 µs | 60,326 µs | 36× |
| `term100` | 6,488 | 262 µs | 50,967 µs | 195× |
| `term_999` | 6,593 | 1,569 µs | 69,092 µs | 44× |
| `term_3` (df = all docs) | 20,000 | 1,280 µs | 9,397 µs | 7× |
| `term100 term_99` (AND) | — | 2,166 µs | — | — |

Reading the table:

- Saturated df (`term_3` in every doc) is the documented worst case:
  block bounds cannot prune when every doc matches and scores cluster,
  so the win shrinks to avoiding tokenization of the corpus per query.
- Build time is builder-bound (single-threaded hash + per-doc sort);
  segment-parallel build is future work, tracked in the README limits.
- Reproduce: `make bench` (prints the same corpus parameters and
  timings on your host; absolute numbers will differ).
