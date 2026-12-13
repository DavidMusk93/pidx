# Benchmark (receipt-rendered)

## Auto-bench perf loop (v0.8.0)

Continuous optimization is adjudicated by flowkit `auto_bench`:
baseline (`40e55bf`) vs candidate binaries must produce identical
result digests, pass MAD gates, and clear the declared margin.
Latest verdicts: round 1 **pass +3.15%** (pooled p95 1.85→1.51 ms);
round 2 **pass +38.97%** (median duration 11.22 s → 8.08 s;
hash-grouped tokenize + reserve-once packing); round 3
**inconclusive** (margin 1.18% < 2.0% gate — correctly not claimed);
round 4 **pass +7.50%** vs v0.9.0 (7.18 s → 6.67 s); round 5
**pass +3.80%** (fused loop); round 6 **pass +17.68%** (sound
WAND pivot after a digest-caught unsound first attempt); round 7
**pass +8.51%** vs v0.11.0 (lazy doc-length array); round 11
**pass +4.72%** vs v0.12.0 (per-doc K tables + chunked hash);
rounds 8-9
(atomic lazy fast paths + seek bypass) **do not beat the v0.12.0
baseline on the synthetic corpus** (+2.88%/+7.15% for baseline,
query-weighted protocol in r9) but improve real-corpus query
medians 2-4x with identical top-10s — shipped with both receipts
attached, no synthetic win claimed. Receipts:
`docs/reports/auto-bench-receipt.json` (r1), `auto-bench-receipt-r2.json`
(r2); profile: `docs/reports/perf-profile.md` (gprof; total CPU −22% r1).

Source of truth: `docs/reports/benchmark-receipt.json`
(schema `pidx-bench-receipt.v1`, git rev `066e654`, gcc 12.2.0 `-O3`,
Intel Xeon E5-2697 v2 @ 2.70 GHz, corpus seed 20261212,
FNV-1a64 `0xefe368749fe9d6d9`, 20,000 docs / 69 MB, Zipf exponent 2.0).
This page is rendered from the receipt; it never recomputes metrics.
Protocol: 3 rounds × 200 iterations per query, top-10; stability gate
relMAD ≤ 0.10 (violations are flagged, not hidden).

| Metric | Value |
| --- | --- |
| Build | 13.67 s (5.05 MB/s), single-threaded |
| Index size | 35,511,956 bytes (0.514× corpus) |
| Open (CRC verified, suffix lazy) | 29.1 ms median |
| Terms / avg doc length | 1,249 views / 663 tokens |

| Query | p50 µs | p95 µs | Median µs | relMAD | Stable | Brute scan µs | Docs matched | Blocks skip/seen | Docs scored |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| `term100` † | 281 | 727 | 384 | 0.135 | **no** | 62,946 | 6,488 | 26/52 | 3,328 |
| `term_99` | 1,733 | 1,980 | 1,960 | 0.093 | yes | 67,325 | 10,902 | 113/259 | 2,802 |
| `term_999` | 1,600 | 2,488 | 1,740 | 0.026 | yes | 81,824 | 6,593 | 118/249 | 2,560 |
| `term_3` (df = all) | 1,478 | 2,215 | 1,501 | 0.013 | yes | 6,409 | 20,000 | 179/265 | 4,352 |
| `term100 term_99` (AND) | 2,786 | 3,835 | 3,034 | 0.036 | yes | 58,777 | 0 (substring) | 0/312 | 2,200 |

† relMAD 0.135 exceeds the 0.10 gate on this run: treat the `term100`
row as indicative only until a stable receipt replaces it.

Reading the counters (required metadata, per query):

- Single-term queries skip blocks header-only (26/52 for `term100`):
  skipped blocks are never decoded.
- Multi-term queries in `term_3`/`term_99` show block-bound pruning
  (179/265, 113/259 skipped) but still decode many blocks for
  candidate advancement — the known BMW-lite limitation, visible in
  `blocks_decoded == blocks_seen` on those rows. Closing it (true
  block skipping in the multi-term path) is frontier item F5/F3 work,
  gated by the same receipt.
- Saturated df (`term_3`, every doc matches) remains the worst case:
  4.3× vs substring scan instead of 35–47× elsewhere.
- Open latency dropped 97 ms → 29 ms with slice-by-8 CRC32C and the
  lazy suffix build (no POST scan at open); remaining open cost is
  dominated by whole-file CRC over 35 MB.

Reproduce: `make bench` (rewrites the receipt; numbers are
host-bound and must be re-measured, not copied).

## Real-corpus CLI smoke (not receipt-grade)

Measured with the v0.3.0 CLI binary on this host (process startup
included in query timings; treat as smoke evidence, not scores):
65 files from ogit + ostore sources (184,333 tokens, 11,054 terms)
indexed in 0.37 s to a 1,046,436-byte snapshot; BM25 and phrase
queries returned in 12–26 ms wall time including process startup.
Corpus: `find src vendor <additional-source-trees>/src -name '*.rs|*.c|*.h|*.html|*.md|*.toml' -size -512k`.
