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
attached, no synthetic win claimed. Round 21 **disqualified** on the
synthetic corpus (digest caught unsound pruning; shipped as the v0.21.0
correctness fix, no perf claim). Round 22 **pass +5.03%** vs `1af1ff4`
(single-term theta gating; both arms eligible, identical digest, oracle
gate green): `docs/reports/auto-bench-receipt-r22.json`. Receipts:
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

## Correctness oracle gate (round 22)

Digest equality between two arms proves only that two builds agree, not
that either is right: v0.20.0's unsound early exit passed the arm-to-arm
digest gate because the baseline carried the same defect. The harness now
carries an independent oracle, `pidx_search_reference`: an exhaustive scan
that shares tokenization, idf and BM25 terms with `pidx_search` but decodes
every posting, scores every doc matching all terms, and applies no block
skipping, no theta early exit and no cursor seeking.

```text
[query]
   |
   +--> [fast path: skip / early exit / seek] --> top10_fast
   |                                                  |
   +--> [reference: full posting scan, no bounds] --> top10_ref
                                                      |
                                                      v
                                          [docid + float score equal?]
                                                      |
                            +-------------------------+-------------------------+
                            |                                                   |
                         yes|                                                 no|
                            v                                                   v
              [receipt: oracle.match = true]              [exit 2 (bench) / 3 (compare)]
              [arm stays eligible]                        [arm disqualified]
```

| Property | Requirement |
| --- | --- |
| Compared | top-k docids **and** float scores, same order (score desc, docid asc) |
| Fast path | `pidx_search`, i.e. whatever pruning the release ships |
| Oracle | `pidx_search_reference`, full scan, fixed answer by construction |
| On mismatch | `build/pidx-bench` exits 2, `build/pidx-compare` exits 3; auto-bench disqualifies the arm |
| Receipt fields | `queries[].oracle.{match,reference_us,reference_docs_scored}`, `oracle_gate.all_match` |

Regime coverage: the seeded `tests/dst.c` corpora top out at 400 docs, i.e.
a saturated term spans a handful of 64-posting blocks, so bounds and early
exits barely fire. `test_wide_df_prune` adds a saturated fixture (8192
docs, `w0` in every doc, `w1..w7` sparse, delete-marked docs, 128+ blocks
per term) scored against the file's own exhaustive BM25 oracle. Evidence
that the regime matters: loosening the suffix bound to `ub_rem <= theta *
1.01` leaves the 120-doc merged fixture with 7 ordering failures but makes
the wide fixture report 28 mismatches, and the exhaustive reference scan
disagrees on the same queries.

Cost of the oracle is a full posting scan (0.8–2.0 ms per query on the
20k-doc synthetic corpus vs 0.13–1.36 ms for the fast path), so it is
measuring infrastructure only — never a serving path.

## Round 22 (theta gating in the single-term path)

The single-term path recomputed theta (the worst of the k current hits) after
*every* scored doc once k hits existed, i.e. a 10-entry scan per doc, even for
docs that could not enter the top-k. The multi-term path already gated both
steps; this round makes the single-term path match:

| Step | Before | After |
| --- | --- | --- |
| Insert decision | full worst-scan per doc | O(1) reject when `score <= theta` |
| Worst-scan | per doc | only on an actual replacement |
| Theta recompute | per doc | only on an actual replacement |

Theta may lag the true worst hit between recomputes, which only makes the
`idf * block_max_norm <= theta` block skip more conservative: skipping stays
sound, and the ordering rule (score desc, docid asc) is unchanged, so the
result digest is untouched (`bc0895...`, identical for both arms).

Evidence:

| Artifact | Result |
| --- | --- |
| Per-query bench (`docs/reports/benchmark-receipt-r22.json`) | `term100` 159.7 → 41.6 µs median (3.8×); other classes 1–3%; oracle match on all five queries |
| Auto-bench (`docs/reports/auto-bench-report-r22.md`) | pass, +5.03% margin over 1af1ff4 (862 → 906 searches/s), both arms eligible, identical digest, MAD inside the 0.10 gate |
| Oracle gate | `oracle_gate.all_match = true` in the round-22 bench receipt; both arms carry the exhaustive reference comparison |

Known residual: pooled p99 in this receipt is 1.53 → 2.24 ms, i.e. the
per-query win did not come with a tail-latency win on this run; the declared
required metric is latency_p999, and the saturated-df classes still dominate
the tail. Do not read this round as a tail-latency improvement.
