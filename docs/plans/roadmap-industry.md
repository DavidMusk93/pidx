# Roadmap: pidx to SOTA (auto-plan)

Status: active plan, revision 2 (2026-12-13). Governs `github.com/DavidMusk93/pidx`.
`ogit` is one consumer that exercises the engine; the engine's target is SOTA on
immutable-snapshot code search, so every frontier item is stated as a contract
that another project could also accept.

## 0. Why this revision exists

Round 23 published "12.9–14× faster than tantivy". That number was empty: pidx
resolved `term_99` to one raw token while the tantivy arm resolved it to three
view tokens on the same run. Two timings of different work are not a comparison.

```text
[query string] --pidx v0.23--> AND(term_99)            -> 37 us
[query string] --tantivy   --> AND(term_99,term,99)    -> 485 us
                                ^ same string, different plan, empty ratio
```

A comparison is a contract, not two stopwatches. Round 24 added a work-identity
gate: both arms must resolve the same term set and agree on df per term before
any latency ratio is emitted (`bench/compare/run_compare.py`). Rows that fail
the gate carry `aligned: false` and no speedup, and the run exits non-zero.

## 1. Aligned position (receipt-bound)

Host `benchmark-host`, gcc 12.2.0 `-O3`, tantivy 0.22.1, 20 000 docs / 69 MB,
3 rounds × 200 iters, medians: `bench/compare/comparison-receipt.json`.

| Query class                           | pidx     | tantivy  | ratio     | pidx rows: decoded postings / scored docs / blocks skipped |
| ------------------------------------- | -------: | -------: | --------: | ---------------------------------------------------------- |
| single token, df 6.6k (`term_99`)     | 43.8 µs  | 82.3 µs  | **1.88×** | 1 792 / 1 792 / 76 of 104                                  |
| single token, df 6.6k (`term100`)     | 59.8 µs  | 87.4 µs  | **1.46×** | 2 048 / 2 048 / 71 of 103                                  |
| single token, df 15.6k (`term_3`)     | 109.0 µs | 185.2 µs | **1.70×** | 2 624 / 2 624 / 202 of 243                                 |
| single token, df 6.6k (`term_999`)    | 54.6 µs  | 76.8 µs  | **1.41×** | 1 728 / 1 728 / 77 of 104                                  |
| two-token AND (6 561 ∩ 6 595 = 2 200) | 941.5 µs | 260.7 µs | **0.28×** | 13 120 / 2 200 / 0 of 206                                  |

Storage, build wall time and build memory on the same corpus:

| Dimension                           | pidx      | tantivy    | ratio |
| ----------------------------------- | --------: | ---------: | ----: |
| index bytes                         | 31.0 MB   | 22.1 MB    | 1.40× |
| build wall time                     | 5.0 s     | 9.2–10.4 s | 0.5×  |
| build peak RSS (VmHWM, median of 3) | 564.7 MiB | 80.9 MiB   | 7.0×  |

So the engine leads single-term pruning by ~1.5–1.9× and trails multi-term by
3.6×. That single row is the plan's centre of gravity.

## 2. First-principles budget

Exact top-k means every candidate that could enter the top-k must be scored, and
one cannot stop before a proven bound says the rest cannot. Three quantities
bound any implementation:

| Quantity                    | Lower bound                                                                 | How to compute it                                                  |
| --------------------------- | --------------------------------------------------------------------------- | ------------------------------------------------------------------ |
| Postings decoded `D`        | postings of the driving term (`df` of the rarest term)                      | dictionary `df`; a candidate can only exist inside the rarest list |
| Documents scored `S`        | `k` plus every doc whose per-doc upper bound exceeds the current k-th score | needs per-term block maxima and the score formula                  |
| Per-posting bookkeeping `C` | one docid advance plus one tf read per decoded posting                      | block layout                                                       |

Current ledger against those bounds:

| Class         | D now vs floor                                                      | S now vs floor                            | per-posting overhead |
| ------------- | ------------------------------------------------------------------- | ----------------------------------------: | -------------------: |
| single token  | 1 792 vs 6 595 df → already prunes 73 % of postings                 | 1 792 = scored every decoded doc          | 24 ns/posting        |
| two-token AND | 13 120 vs 6 561 df → **2.0× over floor** (both lists fully decoded) | 2 200 = **every** intersection doc scored | 72 ns/posting        |

The single-term path already sits near its floor because block bounds let it
skip 71–83 % of blocks undecoded. The multi-term path skips nothing and pays
72 ns per posting — merge bookkeeping, not decode (decode is ~9 ns/posting per
the gprof split). Two independent defects, in this order: redundant posting
walk, then per-candidate cost.

## 3. Frontier

Ordered by measured headroom, each with an acceptance gate and a stop condition.
An item is closed only by a receipt; a theory is not closure.

| #   | Item                                                                                                                        | Acceptance gate                                                                                                                                               | Stop condition                                           |
| --- | --------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------- | -------------------------------------------------------- |
| A1  | Query-path alignment (done)                                                                                                 | both arms report the same term set and df per term; mismatched rows emit no ratio and fail the run                                                            | a gate that cannot distinguish work identity             |
| A2  | Winner-driven intersection: iterate the rarest list, advance the others by block header, keep docid-ascending visit order   | **closed: AND class 3.6× faster, digest and oracle unchanged, auto-bench pass +3.99%** (see §3.2)                                                             | driver df ≥ union size — not met                         |
| A3  | Sound block-max scoring skip in the multi-term path                                                                         | **closed: measured 0.5 % headroom, not built** (see §3.1)                                                                                                     | headroom < 20 % — met                                    |
| A4  | Builder memory: encode each 64-posting block as it fills, drop the 32-byte posting struct and the separate occurrence arena | **closed: 55.8 MiB builder peak vs 80.8 MiB tantivy (0.69×), index bytes identical, build time unchanged** (see §3.3)                                         | index growth > 2 % — not met (byte-identical)            |
| A5  | Index size: 1.40× tantivy today, positions dominate                                                                         | ≤ 1.20× tantivy index bytes at equal query latency                                                                                                            | any recall or latency regression beyond the aligned gate |
| A5b | Drop the stored occurrence count (derivable from tf)                                                                        | **closed: POST 13.50 → 10.86 MiB, index 31.0 → 28.3 MB (1.28× tantivy), digest unchanged**                                                                    | none — measured                                          |
| A5a | Derive line numbers from a per-doc line-transition table (LIDX)                                                             | **closed: POSI 15.45 → 12.98 MiB, index 28.3 → 25.8 MB (1.16× tantivy), digest unchanged**                                                                    | none — measured                                          |
| A4b | Pooled term store on dictionary-heavy corpora                                                                               | **closed: peak 110.5 → 61.7 MiB (−44 %), build 1.7 → 0.8 s, index bytes identical**; entry shrank 104 → 48 B, strings in never-moving chunks, slots by offset | pooled store not beating 110.5 MiB — not met             |
| A6  | Query-level parallelism: independent readers over the same mmap, intra-query work split across cores                        | ≥ 3× single-thread throughput at 4 cores with per-query p50 unchanged                                                                                         | coordination cost exceeding the gain at k = 10           |
| A7  | Decode throughput: varint gap/tf unpack is 13 % of query self time                                                          | ≥ 1.3× decode throughput on the same blocks, oracle green                                                                                                     | share falls below 10 % (then it stops mattering)         |

### 3.1 A3 headroom measurement (closed by evidence)

The format already stores the only sound bound available per block
(`max_norm` = largest BM25 length-normalized tf in the block). The probe
`make wand-probe` (`bench/compare/wand_probe.c`, using the diagnostic
`pidx_term_blocks`) replays the engine's own visit order and asks how many
intersection docs a per-document bound of `sum_t idf_t * max_norm_t(block_t(d))`
could legitimately skip at k = 10:

| Query                   | Candidates | Skippable by bound | Bound / exact score (mean) |
| ----------------------- | ---------: | -----------------: | -------------------------: |
| `term_99` (single term) | 6 595      | 4 859 (**73.7 %**) | 1.53                       |
| `term100 term_99` (AND) | 2 209      | 12 (**0.5 %**)     | 1.54                       |

The same bound that prunes 74 % of a single-term query prunes 0.5 % of an AND
query, because an AND candidate is present in both lists by construction, so
both block maxima are near their maximum at once. Block-max WAND therefore has
no future in this engine's multi-term path: the cost is posting-walk
bookkeeping (72 ns/posting measured) and scoring every intersection doc
(2 200 of 2 200), not wasted scoring. A3 stops here; the lever is A2.

Implied floor for the AND class, using the single-term path as the calibration
(6.6 ns per posting walked, plus BM25 at ~15 ns per scored doc): 6 561 postings
of the rarest list plus 2 200 scored docs is on the order of 80–90 µs, against
941 µs today and 261 µs for the tantivy arm. A2 is therefore the whole game,
and it does not need a new bound — it needs the merge loop to cost what a
sequential scan costs.

### 3.2 A2 result (driver intersection)

The docid-merge walked the union and rescanned all cursors per step; the driver
version touches each posting of the rarest list once, in order, and advances the
others only to answer membership. Visit order stays ascending by docid, scores
are summed in cursor order, so the stored ranking and the result digest
(`9fd7…`) are unchanged and the exhaustive oracle stays green.

| Measurement                                    | Before (docid-merge) | After (driver) | Evidence                                  |
| ---------------------------------------------- | -------------------: | -------------: | ----------------------------------------- |
| AND class, aligned compare (1 000 iters/round) | 941.5 µs             | 262.5 µs       | `bench/compare/comparison-receipt.json`   |
| AND class, bench harness                       | 398.2 µs             | 245.8 µs       | `docs/reports/benchmark-receipt-r25.json` |
| AND p99, bench harness                         | 599–1 672 µs         | 319 µs         | same receipt                              |
| Pooled throughput vs v0.24.0                   | —                    | +3.99 %        | `docs/reports/auto-bench-report-r25.md`   |
| Result digest                                  | `9fd7…`              | `9fd7…`        | unchanged                                 |
| Oracle gate                                    | green                | green          | `oracle_gate.all_match = true`            |

Two negative results came with it, both kept as instructions for later rounds:

- A per-driver-block **suffix bound** was implemented and then removed: it cost
  ~8 % on AND medians (288 → 264 µs across three runs) because the driver is
  already the rarest list, so termination is optimal without any bound. Same
  verdict as the WAND pivot in v0.21.0.
- The **external ratio for the AND class is still unclaimed**: pidx is
  stable at 262–270 µs, the tantivy arm ranged 273/292/383 µs across three
  repeats and fails the stability gate on one of them. The harness withholds
  the ratio rather than averaging an unstable arm.

### 3.3 A4 result (build footprint) and a measurement correction

The v0.24 number in §1 (564.7 MiB) was measured by the comparison harness,
which keeps the whole corpus in memory for its brute scan — 69 MB that the
tantivy arm never pays. That made the build-memory comparison another case of
un-aligned work, just like the query path. `make build-mem` and
`PIDX_BUILD_ONLY=1` now both stream the corpus and report the builder alone:

| Arm (streaming, same corpus)                      | Peak RSS (median of 3) | Build wall | Index bytes |
| ------------------------------------------------- | ---------------------: | ---------: | ----------: |
| pidx v0.26 (block-encode-on-fill)                 | **55.8 MiB**           | 5.4–5.8 s  | 31.0 MB     |
| tantivy 0.22.1 (1 writer thread)                  | 80.8 MiB               | 9.0–10.4 s | 22.1 MB     |
| pidx v0.25 (posting structs, harness-held corpus) | 564.7 MiB              | 5.0 s      | 31.0 MB     |

Design: each 64-posting block is packed the moment it closes (`bt_flush_block`)
and the resulting POST/POSI bytes are kept per term; the 32-byte `bposting_t`
with its two owned pointers exists only below the inline threshold
(≤ PX_INLINE_MAX postings). Score bounds are patched in a final pass
(`builder_patch_bounds`), because the corpus average length is only known at
finish; the packed gaps/tfs are the first two payload streams, so the pass
decodes twice nothing. POSI is streamed per term instead of materializing a
whole-section copy.

What remains is A5: index size is still 1.40× tantivy, and positions dominate.

Frontier graph:

```text
[A1 alignment gate] (closed)
        |
        v
[A2 driver intersection] --> [A3 block-max scoring skip]
        |                              |
        +--------------+---------------+
                       v
              [A4 builder memory] --> [A5 index size]
                       |
                       v
              [A6 query parallelism] --> [A7 decode throughput]
```

## 4. Metric contract

Every number quoted by this plan is one of these, bound to a receipt:

| metric      | definition                                    | unit/clock             | numerator        | denominator                              | aggregation                              | population/window                  | missing/dedup                         | boundary                                  |
| ----------- | --------------------------------------------- | ---------------------- | ---------------- | ---------------------------------------- | ---------------------------------------- | ---------------------------------- | ------------------------------------- | ----------------------------------------- |
| latency     | single top-10 search                          | ms, CLOCK_MONOTONIC    | per-call elapsed | call count                               | median and p95 over 3 rounds × 200 iters | one host, one corpus, warm mmap    | failed calls counted, never dropped   | not a throughput or concurrency claim     |
| ratio       | pidx vs tantivy latency                       | unitless               | tantivy median   | pidx median                              | per query, only when `aligned=true`      | same receipt row                   | misaligned rows have no ratio         | not a cross-corpus or cross-host claim    |
| throughput  | completed searches per second                 | searches/s, wall clock | operations       | wall seconds                             | single run                               | one auto-bench run including build | error count must be 0                 | relative only                             |
| index_bytes | final index file bytes                        | bytes                  | file size        | not applicable (absolute metric, stated) | single build                             | same corpus and flags              | none                                  | not a compression-quality proof           |
| peak_rss    | process high-water resident memory            | MiB, `/proc` VmHWM     | kernel peak      | not applicable (absolute metric, stated) | median of 3 runs                         | builder process, same corpus       | 10 ms polling may miss shorter spikes | not a steady-state production claim       |
| work_ledger | decoded postings, scored docs, skipped blocks | counts                 | library counters | not applicable (absolute metric, stated) | per query                                | one query, one scratch             | counters are per-search and reset     | counters prove work done, not correctness |

## 5. Gates (all required, in order)

1. **Alignment gate** — same term set and same df per term on both arms, else no ratio.
2. **Oracle gate** — `pidx_search_reference` must reproduce the fast path's
   top-k docids *and* float scores; mismatch fails the run (v0.22.0).
3. **Determinism gate** — `make test` on four seeds, including the saturated
   wide-df fixture and the view-alias set-invariance fixture.
4. **Stability gate** — relMAD ≤ 0.10 per query; unstable rows may not be used
   to claim a win.
5. **Identity gate** — receipt carries git rev, compiler, CPU, corpus digest,
   protocol; numbers are never copied between hosts.

## 6. Evidence discipline

- Receipts are immutable once published; a correction is a new block that says
  what was wrong (see the round-23 correction in `docs/benchmark.md`).
- A declared semantics change re-baselines the result digest once, in the
  auto-bench manifest, with the reason recorded next to it.
- Metrics that a harness cannot measure are marked unknown, not zero.
- Perf traces are attribution evidence; they never enter a score.

## 7. Non-goals

- General-purpose search features (facets, fuzzy, analyzers, online updates).
- Beating an external engine on a corpus we did not bind by digest.
- Claiming a ratio from a comparison that has not passed the alignment gate.
