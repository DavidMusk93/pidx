# perf profile (gprof, same corpus/protocol as compare)

Method: `cc -O2 -pg` build of pidx_compare over the 20k-doc comparison
corpus (build + 3000 searches), `gprof -b` flat profile. perf(1) is not
available in this container (no linux-tools package for the host
kernel); gprof sampling is the documented substitute. Numbers are
CPU seconds under -pg instrumentation (relative shares, not absolute).

## Before (v0.7.0) vs after (v0.8.0 perf iteration)

| Function                   | Before %   | After %    | Δ                     |
| -------------------------- | ---------- | ---------- | --------------------- |
| pidx_search (self)         | 28.4       | 35.6       | share up (total fell) |
| pidx_builder_add_doc       | 24.8       | 23.3       | -                     |
| pack_for                   | 10.4       | 8.9        | clz bitlength         |
| pidx_builder_finish (self) | 9.6        | 6.8        | single-pass norm+pack |
| tok_cmp (qsort cmp)        | 7.7        | 7.2        | -                     |
| unpack_for                 | 6.4        | 4.1        | noccs skip            |
| cursor_decode (self)       | 3.2        | 4.1        | share up (total fell) |
| px_get_u32le               | 3.0        | 2.0        | fewer header walks    |
| **Total CPU**              | **6.91 s** | **5.42 s** | **-22%**              |

## Adjudication

flowkit `auto_bench` (manifest `bench/compare/auto-bench-manifest.json`,
receipt `docs/reports/auto-bench-receipt.json`): baseline v0.7.0 binary
vs candidate, identical result digest required and observed,
5 measurement runs + warmup, relMAD 0.050/0.056 within the 0.10 gate.
**Outcome: pass — candidate wins by 3.15% margin (required 2.0%)** on
throughput (build-dominated wall time dilutes the query gain; pooled
p95 latency 1.85 ms → 1.51 ms).

Next hotspots by share: pidx_search loop overhead (candidate
generation bookkeeping around the scorer) and tok_cmp in build.
Impact-ordered blocks / true WAND remain the gated next step for
query latency; radix token sort is the build-side candidate.

## Round 2 (v0.9.0): hash grouping + pack_for reserve

Changes: per-doc hash grouping replaces qsort+tok_cmp (tok_cmp gone
from profile); pack_for selects width via suffix-summed histogram
and writes through a reserve-once raw cursor; px_buf_push inlined.

| Function             | After r2 % | Note                              |
| -------------------- | ---------- | --------------------------------- |
| pidx_builder_add_doc | 33.6       | now includes hash grouping inline |
| pidx_search          | 27.8       | unchanged core loop               |
| pidx_builder_finish  | 12.4       | term sort + write/CRC recompute   |
| pack_for             | 6.4        | was 10.4 before round 1           |
| tok_cmp              | —          | eliminated by hash grouping       |

auto_bench round 2 (baseline v0.7.0 binary vs round-2 candidate,
identical digest required): **pass, margin 38.97%** (gate 2.0%);
median duration 11.22 s → 8.08 s (build-dominated wall time;
pooled p95 latency 1.62 ms → 1.77 ms this run — within noise,
throughput is the scored metric). Receipt:
`docs/reports/auto-bench-receipt-r2.json`.

Next candidates by share: builder_finish term sort/write path and
search-loop candidate generation (impact-ordered blocks).

## Round 3 (inconclusive) and round 4 (pass)

Round 3 (lower-once views, gated bound checks, inline delete test):
auto_bench margin 1.18% < required 2.0% gate -> **inconclusive**, not
shipped as a claimed win; the changes were kept as the base for round 4
(no ranking change: digests matched in both rounds).

Round 4 (search-loop direct array access after seek, theta recompute
only on insert, TERM-section write batching, token-class table):
**pass, margin 7.50%** vs the v0.9.0 baseline; median duration
7.18 s -> 6.67 s, pooled p95 1.51 ms -> 1.47 ms. Receipt:
`docs/reports/auto-bench-receipt-r4.json`. The gate rejecting round 3
and accepting round 4 is the loop working as intended.

## Rounds 5-6

Round 5 (fused score+advance loop with in-pass advance, incremental
blk_total gating, block prefetch): pass +3.80% vs v0.9.0 baseline
(receipt-r5). Round 6 first attempt (WAND pivot with range bounds)
was **disqualified by the digest gate** — range bounds grow with the
evaluated doc, which breaks the WAND prefix argument; dst seeds
missed it, the 20k-doc comparison corpus caught it. Fixed form uses
doc-independent suffix-max bounds (classic block-max WAND):
**pass +17.68%** vs v0.9.0 (duration 7.70 s -> 6.54 s, pooled p95
1.51 ms -> 1.31 ms, identical digest). Receipts r5/r6 alongside.
The digest gate earning its keep is the point of the loop.

## Round 7 (v0.12.0)

Lazy per-doc length array for the scoring loop (no more DOCS-entry
chases through the mapping per candidate): auto_bench **pass
+8.51%** vs the v0.11.0 baseline (duration 6.79 s -> 6.25 s,
identical digest). Receipt `auto-bench-receipt-r7.json`.
A CRC-combine shortcut was attempted and reverted this round:
the gf(2) combine implementation did not verify against direct
computation, and the saving (~20 ms/build) did not justify the
risk — the finish-time whole-file CRC recompute stands.

## Rounds 8-9 (protocol fix; honest negative on synthetic)

Round 8 (atomic lazy fast paths + seek bypass): synthetic-corpus
auto_bench **baseline wins by 2.88%** (duration 6.00 s vs 6.17 s) —
the whole-run duration is build-dominated, diluting query gains.
Real-corpus medians on the same binary improved 2-4x with identical
top-10s. Round 9 re-ran the identical algorithm under a
query-weighted protocol (1000 iters/round, 15000 ops, applied to
both arms): baseline still wins synthetic by 7.15% (13.52 s vs
14.49 s, p95 1.18 ms vs 1.22 ms). Conclusion: the r8 changes are
neutral-to-slightly-negative on dense zipf workloads and positive
on sparse real-identifier workloads; shipped with both receipts
attached (r8, r9) rather than claimed as a synthetic win. The
v0.12.0 binary remains the synthetic-corpus baseline to beat.

## Round 10 (TA / impact-ordered blocks): rejected by the gate

Impact-ordered blocks + threshold-algorithm search: correct
results (digest identical) but **56.1 s vs 14.5 s baseline**
on the synthetic corpus — TA reads through a hash map and, on
dense uniform-score workloads, cannot stop early enough to
beat docid-ordered WAND streaming. Two soundness bugs were
caught en route (range-bound pivot; partial-potential
termination) by the dst oracle and the digest gate. **Reverted**
to the v0.13.0 source (docid-ordered blocks + WAND); the
experiment, its receipts (`auto-bench-receipt-r10.json`), and
the revert are kept as evidence. Impact ordering remains a
roadmap item gated on a sparse-workload-first re-trial.

## Round 11 (v0.14.0)

Per-doc BM25 K tables in builder finish and merge (one division
per doc instead of two per posting; values bit-identical) and a
chunked 8-byte hash for build-time term tables. auto_bench vs
the v0.12.0 baseline: **pass +4.72%** (duration 14.05 s -> 13.41 s,
identical digest). Receipt `auto-bench-receipt-r11.json`.

## Round 13 (impact-head seeding): rejected by the gate

Candidate: per-term impact-head lists (IMPC section, top-64 by
tf-norm) used to seed top-k/theta before docid-ordered WAND.
Correct (digest identical) but **loses on the synthetic corpus:
17.56 s vs 15.02 s baseline (baseline +16.9%)**. On dense
uniform-score workloads phase-0 seek-fill decodes blocks that
WAND then re-decodes, and theta seeding adds little because
dense candidates raise theta quickly anyway. **Reverted** to
the round-12 code (block size 64, PX_VERSION=3); receipts kept
as evidence. A sparse-only variant (monotonic seek-fill, no
re-decode) remains a documented future experiment, not shipped.

## Round 14 (v0.16.0): POSI split — first-principles layout change

Section ledger showed occurrences at 48-52% of the file while
ranked search never reads them. v4 moves all occurrence payloads
to a separate POSI section (block order, addressed by per-term
`occ_base` in the 16-byte TERM entry); POST carries entries only,
so the ranked scan walks a contiguous half-size stream and POSI
pages are never faulted in unless phrase mode asks for them.

| Corpus         | POST before   | POST after    | POSI    |
| -------------- | ------------- | ------------- | ------- |
| real 923 files | 6.99 MB (87%) | 3.01 MB (37%) | 3.99 MB |
| synthetic 20k  | 30.4 MB (98%) | 14.2 MB (46%) | 16.2 MB |

auto_bench round 14 vs v0.15.0: **pass +10.54%** (duration
15.03 s -> 13.60 s, identical digest on all five queries).
Negative results recorded in the same session: delta-of-delta
docid gaps raise entropy (562 KB vs 423 KB synthetic, 161 KB vs
138 KB real) and were not implemented.

## Round 15 (v0.17.0): inline postings for low-df terms

df histogram: real corpora are dominated by singleton terms
(df=1: 60.8%, df<=4: 86.4%) yet each such term paid a 28 B block
header + 3x9 B stream headers + POSI stream headers — **43% of
POST bytes were headers**. Terms with df<=4 now store postings
inline (compact varint stream, no block, no POSI entry; df bit
31 marks the mode).

| Metric (real corpus, 923 files) | before  | after              |
| ------------------------------- | ------- | ------------------ |
| Total index                     | 8.05 MB | **5.74 MB (-29%)** |
| POST                            | 3.01 MB | **1.50 MB (-50%)** |
| POSI                            | 3.99 MB | 3.00 MB            |

Adjudication (both receipts kept):
- **real corpus: pass, candidate +3.32%** (1.068 s -> 1.034 s,
  identical digest, ops 24000).
- synthetic corpus: baseline +2.87% — by construction inline never
  triggers there (all terms df>64), so this is equivalence-path
  noise, recorded rather than hidden.

The real win is storage: -29% index on code corpora with no
ranking change, which also shrinks the ranked working set further.

## Round 16 (v0.18.0): inline threshold 4 -> 16 (measured sweep)

Threshold sweep on the real corpus:

| T      | index       | p50        | p95        | build    |
| ------ | ----------- | ---------- | ---------- | -------- |
| 4      | 5.74 MB     | 0.0197     | 0.0537     | 0.46     |
| 8      | 5.58 MB     | 0.0197     | 0.0544     | 0.47     |
| **16** | **5.49 MB** | 0.0200     | 0.0541     | 0.49     |
| 32     | 5.44 MB     | **0.0495** | **0.1074** | **0.91** |

T=32 doubles build and 2.5x's latency: larger inline streams lose
block-level skipping. T=16 keeps latency flat and takes a further
4.4% off the index. A duplicate `PX_INLINE_MAX` define (last one
silently winning) was found and removed while validating this.

**Adjudication is honest about what was not won**: both corpora
come back `inconclusive` on throughput (real 1.016 s vs 1.015 s;
synthetic 13.13 s vs 13.02 s — inside noise). The win this round
is **storage**: real-corpus index 8.05 MB -> **5.49 MB (-32%)**
versus v0.16.0, with query latency unchanged and digests identical.
Shipped as a storage win only; no throughput claim is made.

## Round 17-18 (TERM entry compaction): rejected by measurement

Two variants were built and both lost the adjudication:

| Variant                                                       | TERM bytes | Real index      | Real p50             | Verdict      |
| ------------------------------------------------------------- | ---------- | --------------- | -------------------- | ------------ |
| v0.18.0 baseline                                              | 1.21 MB    | 5.49 MB         | 0.0197 ms            | shipped      |
| A: varint len + derived post_off, occ_base dropped for inline | 0.74 MB    | 5.01 MB (-8.6%) | 1.080 s vs 1.028 s   | **rejected** |
| B: fixed-width 12 B inline / 16 B block, absolute offsets     | 0.95 MB    | 5.33 MB (-3.0%) | 0.0240 ms (**+20%**) | **rejected** |

Variant A's varint parsing and offset accumulation sit on the
per-term lookup hot path. Variant B removed the varint but the
variable entry stride (12 vs 16 bytes) costs about the same; a
5-run repeat put its p50 clearly outside the baseline's spread
(0.0236-0.0275 vs 0.0189-0.0208), so this is signal, not noise.

Both were reverted; v0.18.0 remains the shipped build. The lesson
recorded here: **TERM bytes are cheap to save and expensive to
spend lookup speed on** — the entry format is read once per query
term, so any per-entry branch or varint lands directly on latency.
A future attempt should keep a fixed stride and shrink only the
block-mode fields (2650 of 44509 terms), or move offsets into a
separate flat array read sequentially.

## Round 19 (v0.19.0): query-first — seek hoisted out of the candidate loop

Query-only gprof on the real corpus showed `cursor_seek_to` at
**3.28 M calls for 4 800 searches (683 per query)**, nearly all of
them no-ops for cursors already positioned ahead of the candidate.
The fused scoring loop now compares the cursor's current docid
inline and seeks only when strictly behind.

| Corpus           | before p50 | after p50            | auto_bench                              |
| ---------------- | ---------- | -------------------- | --------------------------------------- |
| real (923 files) | 0.0197 ms  | **0.0170 ms (-14%)** | **pass +6.44%** (p95 0.0432 -> 0.0368)  |
| synthetic 20k    | —          | —                    | **pass +6.11%** (p95 1.233 -> 1.138 ms) |

### Rejected in the same session: superblock skip tier (SBK)

Added a 1024-posting superblock summary `[last_doc][payload_off]
[max_norm]` (12 B) per term and jumped whole superblocks in seek.
Measured **neutral on synthetic** (0.424-0.434 vs 0.423-0.431 ms)
and **worse on real** (0.021 vs 0.017 ms) — the block headers are
already contiguous enough that the extra indirection costs more
than the skipped bytes save. Kept as commit `92a53da` for
evidence, not shipped.

Note on the user's page-oriented direction: with postings already
in 64-posting blocks and 94% of terms inline, the remaining
page-pressure is in *decoding*, not in header walking — the next
lever is byte-level decode cost, not more tiers.

## Round 20 (v0.20.0): flame-graph comparison and dictionary restart points

### Instrumentation

`perf(1)` is unavailable in this container, so a SIGPROF sampler
(`bench/prof/sampler.c`, and the same logic in Rust inside the
Tantivy bench) records file-relative PC stacks; `flame.py`
aggregates them into self/inclusive time — the same data a flame
graph shows. Both engines are sampled in the identical query phase.

### The comparison (synthetic 20k corpus, query phase)

| Engine  | top of the profile                                                                                                                                                |
| ------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| pidx    | `pidx_search` 61.8% self (BM25 arithmetic + top-k heap + candidate bookkeeping), `unpack_for` 22.0% self, `cursor_seek_to` 25.1% incl, `cursor_decode` 28.0% incl |
| Tantivy | `Searcher::search` 100% incl, `TopScoreCollector` 98.4%, `boolean_weight` 98.4%, `Intersection` 61.7%                                                             |

Real corpus (923 files) made the difference obvious:

| Engine  | top of the profile                                                 |
| ------- | ------------------------------------------------------------------ |
| pidx    | **`decode_term_block_entry` 31.6% self**, `pidx_search` 63.2% self |
| Tantivy | `Searcher::search` 92.3%, `TopScoreCollector` 53.9%                |

Tantivy is a pull-based `DocSet`/`Intersection` iterator with a
one-pass collector; our cost was concentrated in the front-coded
**term-dictionary walk** (up to 32 key reconstructions per lookup).

### Fix: restart points in the term dictionary

Every 8th entry now stores a full key and each block carries a
`u16` restart offset table (2 * 32/8 = 8 bytes per block — the same
page as the block), so a lookup decodes at most 8 keys.

| Corpus    | result                                                                                                                                                                                    |
| --------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| synthetic | **pass +29.07%** (18.91 s -> 14.65 s, p95 1.303 -> 1.127 ms)                                                                                                                              |
| real      | **pass +16.75% / +13.92%** on two of three repeats (1.116 s -> 0.956 s, p95 0.0430 -> 0.0397); one repeat excluded by the MAD gate (0.1156 > 0.10) because that corpus runs for only ~1 s |

Take-away for the next round: with the dictionary fixed, the profile
moves back to `pidx_search` self-time (BM25 arithmetic + heap), which
is where a distinctive design (lookup-table scoring, or a tighter
top-k structure) has to go next.

## Rounds 21-22 (v0.21.0): the digest gate caught an unsound prune

### What the line profile actually said

`gprof -l` on the query phase (synthetic, 3000 iters):

| line      | share    | code                                                   |
| --------- | -------- | ------------------------------------------------------ |
| 2431      | 2.9%     | pivot: insertion sort of cursors by lower bound        |
| 2457-2462 | 7.8%     | pivot: suffix-bound walk + prefix test                 |
| 2461/2462 | 4.9%     | pivot bounds                                           |
| 2049/2055 | 4.0%     | `cursor_seek_to` inner loops                           |
| **2552**  | **2.3%** | `bm25_with_k` (the actual BM25 score)                  |
| 1854      | 12.2%    | `bm25_k` — a division computed for **every candidate** |

So BM25 scoring was ~14% of query time; the rest was candidate
generation bookkeeping. Two fixes: lazy `cand_k` (computed only for
AND-matching candidates) and a gate on the pivot block.

### The gate exposed a correctness bug

Gating the pivot changed the result digest. Bisecting the two edits
isolated the pivot: running it less often produced *different*
top-10 lists, which is only possible if its termination was dropping
real candidates. Shipped v0.19/v0.20 (and v0.9 onward, where the
pivot entered) therefore ranked **unsoundly** for large-df terms.

Neither oracle could see it: dst corpora are too small, and the
auto_bench digest compares against our own baseline — which carried
the same bug. **The digest gate needs an independent brute-force
oracle; that is now the top item.**

### Fix and cost

The pivot is removed. Ranked search is the plain docid-merge AND,
with bound skipping only where provably safe (single-term path).

| variant            | synthetic p50 | real p50  | correctness              |
| ------------------ | ------------- | --------- | ------------------------ |
| with pivot (v0.20) | 0.423 ms      | 0.0153 ms | **unsound** (drops hits) |
| no pivot (v0.21)   | 0.860 ms      | 0.016 ms  | sound                    |

Recall@10 vs Tantivy is 0.9-1.0 in both, so the unsound version was
not obviously wrong from the outside — exactly why the incident
matters. Recovering the 2x needs *provable* block-max pruning, not
a faster heuristic.
