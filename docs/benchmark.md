# Benchmark (receipt-rendered)

Every number on this page comes from a run of one of the gates below; a claim
that no gate covers is not made here.

| Gate        | Command                                            | Proves                                                           |
| ----------- | -------------------------------------------------- | ---------------------------------------------------------------- |
| Oracle      | inside `make bench` / `make compare`               | fast path == exhaustive reference scan (docids and float scores) |
| Alignment   | `make compare`                                     | both engines resolved the same term set against the same `df`    |
| Determinism | `make test`                                        | four seeds vs brute-force oracles, saturated fixture included    |
| Sanitizers  | `make test-asan`                                   | ASan + UBSan + leaks over the same suite                         |
| Corruption  | `make test`                                        | 200 damaged variants: no fault, never more than `k` hits         |
| Concurrency | `make test`                                        | four threads on one reader match the single-threaded run         |
| Cost model  | `make cost-model`                                  | shipped bytes against the data's own entropy bound               |
| Headroom    | `make for-headroom` / `for-widths` / `ef-headroom` | whether a candidate encoding can still beat what ships           |
| Layout      | `make lint-docs`                                   | Markdown tables and ASCII graphs                                 |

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

| Metric                           | Value                                |
| -------------------------------- | ------------------------------------ |
| Build                            | 13.67 s (5.05 MB/s), single-threaded |
| Index size                       | 35,511,956 bytes (0.514× corpus)     |
| Open (CRC verified, suffix lazy) | 29.1 ms median                       |
| Terms / avg doc length           | 1,249 views / 663 tokens             |

| Query                   | p50 µs | p95 µs | Median µs | relMAD | Stable | Brute scan µs | Docs matched  | Blocks skip/seen | Docs scored |
| ----------------------- | ------ | ------ | --------- | ------ | ------ | ------------- | ------------- | ---------------- | ----------- |
| `term100` †             | 281    | 727    | 384       | 0.135  | **no** | 62,946        | 6,488         | 26/52            | 3,328       |
| `term_99`               | 1,733  | 1,980  | 1,960     | 0.093  | yes    | 67,325        | 10,902        | 113/259          | 2,802       |
| `term_999`              | 1,600  | 2,488  | 1,740     | 0.026  | yes    | 81,824        | 6,593         | 118/249          | 2,560       |
| `term_3` (df = all)     | 1,478  | 2,215  | 1,501     | 0.013  | yes    | 6,409         | 20,000        | 179/265          | 4,352       |
| `term100 term_99` (AND) | 2,786  | 3,835  | 3,034     | 0.036  | yes    | 58,777        | 0 (substring) | 0/312            | 2,200       |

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
Corpus: `find src vendor <additional-source-trees> -name '*.rs|*.c|*.h|*.html|*.md|*.toml' -size -512k` (operator-local; not distributed).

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
   |
   +--> [reference: full posting scan, no bounds] --> top10_ref
                                                       |
                                                       v
                                               [docid + float score equal?]
                                                       |
                                                       +-- yes --> [receipt: oracle.match = true; arm eligible]
                                                       |
                                                       +-- no ---> [exit 2 bench / 3 compare; arm disqualified]
```

| Property       | Requirement                                                                               |
| -------------- | ----------------------------------------------------------------------------------------- |
| Compared       | top-k docids **and** float scores, same order (score desc, docid asc)                     |
| Fast path      | `pidx_search`, i.e. whatever pruning the release ships                                    |
| Oracle         | `pidx_search_reference`, full scan, fixed answer by construction                          |
| On mismatch    | `build/pidx-bench` exits 2, `build/pidx-compare` exits 3; auto-bench disqualifies the arm |
| Receipt fields | `queries[].oracle.{match,reference_us,reference_docs_scored}`, `oracle_gate.all_match`    |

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

| Step            | Before                  | After                             |
| --------------- | ----------------------- | --------------------------------- |
| Insert decision | full worst-scan per doc | O(1) reject when `score <= theta` |
| Worst-scan      | per doc                 | only on an actual replacement     |
| Theta recompute | per doc                 | only on an actual replacement     |

Theta may lag the true worst hit between recomputes, which only makes the
`idf * block_max_norm <= theta` block skip more conservative: skipping stays
sound, and the ordering rule (score desc, docid asc) is unchanged, so the
result digest is untouched (`bc0895...`, identical for both arms).

Evidence:

| Artifact                                                    | Result                                                                                                                  |
| ----------------------------------------------------------- | ----------------------------------------------------------------------------------------------------------------------- |
| Per-query bench (`docs/reports/benchmark-receipt-r22.json`) | `term100` 159.7 → 41.6 µs median (3.8×); other classes 1–3%; oracle match on all five queries                           |
| Auto-bench (`docs/reports/auto-bench-report-r22.md`)        | pass, +5.03% margin over 1af1ff4 (862 → 906 searches/s), both arms eligible, identical digest, MAD inside the 0.10 gate |
| Oracle gate                                                 | `oracle_gate.all_match = true` in the round-22 bench receipt; both arms carry the exhaustive reference comparison       |

Known residual: pooled p99 in this receipt is 1.53 → 2.24 ms, i.e. the
per-query win did not come with a tail-latency win on this run; the declared
required metric is latency_p999, and the saturated-df classes still dominate
the tail. Do not read this round as a tail-latency improvement.

## Round 23 (query planner: view aliases are recall-only)

The measured gap to the Rust arm was never the language. A token like
`term_99` resolved to four AND terms (`term_99`, `term`, `99`, and the
camel/digit split), and `term` is the saturated view of the corpus' hot
token: every query re-walked a 20 000-doc posting list it did not need and
scored the same occurrence twice. Tantivy resolves the same query to one or
two lists, which is where its advantage came from.

Design rule now enforced: **index-side views are a recall aid, not a query
constraint and not BM25 mass.** The proof is structural, not empirical: a
document that contains token `t` necessarily contains every snake/camel view
of `t` (they are emitted from the same occurrence), so `docs(t) ⊆ docs(v)` for
each view `v`; an AND over raw tokens therefore already implies every view
constraint, and re-requiring a view cannot remove a document — it can only
walk extra posting lists and double count the occurrence's score mass.

```text
[query token term_99]
        |
        +--> v0.22: AND(term_99, term, 99) + BM25 over all three
        |        term df = 20000 (saturated)  -->  3 posting walks
        |
        +--> v0.23: AND(term_99) + BM25 over term_99
                 uses the fact docs(term_99) subset docs(term)
                 and docs(term_99) subset docs(99)   -->  1 posting walk
```

| Query (20k docs, same host) | v0.22 median | v0.23 median | tantivy (unaudited, see correction) |
| --------------------------- | -----------: | -----------: | ----------------------------------: |
| `term_99`                   | 970 µs       | 37 µs        | 485 µs                              |
| `term_3`                    | 2063 µs      | 51 µs        | 670 µs                              |
| `term_999`                  | 1369 µs      | 34 µs        | 475 µs                              |
| `term100`                   | 199 µs       | 40 µs        | 78 µs                               |
| `term100 term_99` (AND)     | 1227 µs      | 401 µs       | 503 µs                              |

The v0.22 → v0.23 columns are a same-engine A/B and stand on their own. The
tantivy column of that run does **not**: see the correction below.

Evidence: `docs/reports/benchmark-receipt-r23.json` (per-query receipt,
`oracle_gate.all_match = true`, so the exhaustive reference scan still agrees
with the fast path) and `bench/compare/comparison-receipt.json` (external
engine, same corpus, recall@10 per query).

Correction (round 24): the "12.9–14× faster than tantivy" comparison first
written here was **misaligned**. pidx v0.23 resolved `term_99` to one raw
token while the tantivy arm in that run still resolved it to three view
tokens, so the two arms executed different work and the ratio was empty. The
v0.22 → v0.23 internal numbers above are unaffected (same engine, same term
set, only the plan changed). Round 24 added a work-identity gate to the
comparison harness and re-measured; the aligned position is in the roadmap
(`docs/plans/roadmap-industry.md`) and in
`bench/compare/comparison-receipt.json`.

Ranking model change, stated explicitly: dropping the alias terms removes
their BM25 mass, so scores and therefore some orderings change. Verified
drift on the comparison corpus: four of five queries return the **identical**
top-10; the two-token AND query reorders one position. `tests/dst.c` gained
`test_view_alias_invariance`, which asserts matched-set equality between the
raw-token AND and the exhaustive view AND on the seeded corpus. Recall@10
against the then-current tantivy arm was 1.0/0.9/1.0/1.0/0.9; after round 24
aligned both arms on raw tokens, recall stays 1.0/0.9/1.0/1.0/0.9 and the
residual 0.9 rows are the fieldnorm quantization difference, not a
regression.

Boundary: because the ranking model is deliberately re-baselined (result
digest `bc0895…` → `9fd7…`), an identical-digest auto-bench verdict **cannot**
be produced against a v0.22 arm; the numbers above are same-host A/B
medians, not an auto-bench score. `bench/compare/auto-bench-manifest.json`
records the new digest, and the next round's candidate is adjudicated against
this commit.

## Build memory: where the 7× goes (open item)

Peak RSS for the 20 000-doc / 69 MB corpus build, sampled from `/proc`:

| Arm                       | Peak RSS (median of 3) | Index bytes |
| ------------------------- | ---------------------: | ----------: |
| pidx builder              | 564.7 MiB              | 31.0 MB     |
| tantivy writer (1 thread) | 80.9 MiB               | 22.1 MB     |

Instrumented breakdown at `pidx_builder_finish` (temporary probe, not in tree):

| Component                   | Bytes     | Note                                                          |
| --------------------------- | --------: | ------------------------------------------------------------- |
| `bposting_t` array capacity | 324.0 MiB | 10.6 M slots × 32 B (8.34 M live posts, doubling slack ~27 %) |
| occurrence arena            | 83.0 MiB  | 10.84 M occ pairs × 8 B (`lines` + `seqs` u32)                |
| term table + doc slots      | 0.3 MiB   | 1 249 terms                                                   |
| write buffers / doc store   | ~30 MiB   | index file assembled in memory                                |

So the peak is architectural: 32 bytes per posting (two owned pointers and a
count) plus one arena record per occurrence, all held until finish. A buddy
allocator would tighten fragmentation and churn — it would **not** remove the
per-posting footprint, which is where 7× comes from. The designed fix is to
encode each 64-posting block *as it fills* (the on-disk block is already
64 postings in docid order, and block bounds are computed per block), so live
bytes become O(index bytes) instead of O(posting structs):

```text
[v0.23 builder]
[per-term realloc array of 32 B structs] + [occ arena]
        |                                   |
        +-------- held until finish --------+  peak = 407 MiB structures

[designed builder]
[per-term 64-posting block buffer: encode on fill, keep bytes + bounds]
        |
        v
   peak = encoded bytes (index-sized) + doc store, no pointer per posting
```

Gated next: block-encode-on-fill, a 16-byte posting descriptor if any struct
survives, then re-measure peak RSS (target: within 1.5× of the tantivy arm)
before claiming anything.

## Round 24 (comparison alignment gate + multi-term headroom)

Two things were wrong and both are now instruments rather than prose.

**The comparison did not align work identity.** Round 23's "12.9–14× vs
tantivy" compared one resolved term against three: same query string, different
plans. `bench/compare/run_compare.py` now requires both arms to report the
same term set and the same df per term (`terms` arrays from
`bench/compare/pidx_compare.c` and `tantivy-bench`), refuses to emit a speedup
for any row that fails, and exits non-zero. `tantivy-bench` also stopped
view-expanding its queries, so both engines resolve a query the same way.

Aligned position (`bench/compare/comparison-receipt.json`):

| Query             | pidx     | tantivy  | ratio     |
| ----------------- | -------: | -------: | --------: |
| `term_99`         | 43.8 µs  | 82.3 µs  | 1.88×     |
| `term100`         | 59.8 µs  | 87.4 µs  | 1.46×     |
| `term_3`          | 109.0 µs | 185.2 µs | 1.70×     |
| `term_999`        | 54.6 µs  | 76.8 µs  | 1.41×     |
| `term100 term_99` | 941.5 µs | 260.7 µs | **0.28×** |

**Multi-term block-max pruning is dead on arrival — measured, not assumed.**
`make wand-probe` replays the engine's visit order and counts how many
intersection docs the only sound stored bound (per-block `max_norm`) could
skip: 73.7 % on a single-term query, **0.5 % on the two-term AND**. An AND
candidate is in both lists by construction, so both block maxima are near their
peak simultaneously and the bound stops discriminating. The AND path's 941 µs
is not wasted scoring (it scores exactly the 2 200 intersection docs); it is
72 ns per posting walked, ten times the single-term path's 6.6 ns. The lever is
the merge loop, not the bound.

## Round 25 (driver-based multi-term intersection)

The multi-term path used to walk the union of the posting lists: every step
rescanned all cursors for the minimum and then revisited them to seek and
score. It now drives from the rarest term's list, in order, and advances the
others only far enough to answer membership; whole blocks are skipped by
header when the target lies past them. Visit order stays ascending by docid and
scores are summed in cursor order, so the ranking (and the digest `9fd7…`) is
unchanged, and the exhaustive oracle stays green.

| Measurement                                       | v0.24 (merge) | v0.25 (driver) |
| ------------------------------------------------- | ------------: | -------------: |
| AND class, aligned compare, 1 000 iters/round     | 941.5 µs      | 262.5 µs       |
| AND class, bench harness                          | 398.2 µs      | 245.8 µs       |
| AND p99, bench harness                            | 599–1 672 µs  | 319 µs         |
| pooled throughput vs v0.24.0 (auto-bench, 5 runs) | —             | **+3.99 %**    |

Receipts: `docs/reports/benchmark-receipt-r25.json` (oracle gate green),
`docs/reports/auto-bench-report-r25.md`, `bench/compare/comparison-receipt.json`.

Removed on the way: the per-driver-block suffix bound (it made AND medians 8 %
slower — the driver is already the rarest list) and the whole lazy suffix-max
machinery behind it, which no longer had a caller.

Comparison protocol change: a single 3 × 200 run per arm is not stable on this
host, so both harnesses now run 1 000 iterations per round and the comparison
repeats each arm three times, reporting the median of run medians plus every
repeat's stability flag. Rows where either arm is unstable carry no ratio —
which is currently the AND row: pidx 262–270 µs versus tantivy 273/292/383 µs.

## Round 26 (builder memory: encode on fill)

The builder used to keep one 32-byte posting struct per (doc, term) pair plus an
arena record per occurrence, all alive until `finish`: 324 MiB of structs and
83 MiB of occurrences for this corpus. Each 64-posting block is now packed the
moment it closes and only its encoded bytes are kept, so builder memory tracks
the encoded index instead of the posting count. Score bounds are patched once at
finish, after the corpus average length is final; POSI is streamed per term
rather than copied into a whole-section buffer.

Measurement correction: the earlier 564.7 MiB figure came from the comparison
harness, which retains the 69 MB corpus for its brute scan — memory the tantivy
arm never pays. Both arms can now be measured streaming the corpus
(`make build-mem`, `PIDX_BUILD_ONLY=1`):

| Arm (streaming, same corpus, median of 3) | Peak RSS     | Build wall | Index bytes |
| ----------------------------------------- | -----------: | ---------: | ----------: |
| pidx v0.26                                | **55.8 MiB** | 5.4–5.8 s  | 31.0 MB     |
| tantivy 0.22.1 (1 thread)                 | 80.8 MiB     | 9.0–10.4 s | 22.1 MB     |

Index bytes are byte-identical to v0.25 (31,044,524), the result digest is
unchanged (`9fd7…`), and the oracle gate stays green
(`docs/reports/benchmark-receipt-r26.json`).

## Round 34 (real-corpus query gate)

Every aligned number so far came from the synthetic corpus, which has hot
saturated tokens. The same aligned harness now also runs over 2 128 C headers
(10.6 MB, 140k terms), with queries chosen from real identifiers:

| Query               | df          | pidx    | tantivy | ratio                         |
| ------------------- | ----------: | ------: | ------: | ----------------------------: |
| `unsigned`          | 558         | 13.6 µs | 12.2 µs | 0.90×                         |
| `static`            | 219         | 7.8 µs  | 8.5 µs  | 1.09×                         |
| `size_t`            | 267         | 7.2 µs  | 8.2 µs  | ratio withheld (unstable arm) |
| `volatile`          | 34          | 1.9 µs  | 5.0 µs  | **2.61×**                     |
| `struct file` (AND) | 1 197 ∩ 974 | 41.5 µs | 42.0 µs | 1.01×                         |

So on ordinary code the engine was at parity, with 2.6× on a rare term and
slightly behind on the densest single term. The working model: our per-query
fixed cost is ~1.9 µs against the Rust arm's ~5 µs, while its per-posting cost
was lower than ours (≈13 ns vs ≈21 ns over `unsigned`). The synthetic corpus hid
this because its posting lists are dense enough for block skipping to dominate.

**Fixed in round 35** by a per-document BM25 length table (`k1*(1-b+b*dl/avg)`
computed once per doc, lazily, at 8 bytes/doc): real-code rows went from 0.90×
to 1.12× (`unsigned`), 1.09× to 1.24× (`static`), 2.61× to 2.88× (`volatile`)
and 1.01× to 1.22× (the AND row); the synthetic rows improved too (2.79×,
2.30×, 4.01×, 3.01×, AND 1.14×). Scores are bit-identical because the table
holds the same expression the scorer used, so the result digest is unchanged and
the oracle gate stays green. Every row of both corpora now favours the engine.

Receipt: `bench/compare/comparison-realq-receipt.json`. Roadmap item A8 covers
the per-posting decode cost, which is what this gate points at; the index-size
gap here (7.09 MB vs 5.56 MB) is the term dictionary at 140k terms, already
priced in `docs/cost-model.md` §6.

## Round 36 (LEB128 decoder: word load, adaptive first byte)

The varint codec was a per-byte loop. Following the shift-DFA shape that
cmake-foundation uses for UTF-8 (one transposed table indexed by the symbol, no
per-byte branch), the LEB128 analogue is: one 64-bit word load, find the first
clear high bit with `ctz`, compact the 7-bit payloads in one pass. Two things
had to be true for that to be a win, and the measurement said only one was:

| Distribution                                           | Byte loop   | Word decoder   | Result      |
| ------------------------------------------------------ | ----------: | -------------: | ----------: |
| posting-stream shape (90 % < 128 B, avg 1.12 B/varint) | 4.7–5.3 ns  | **4.3–4.5 ns** | 7 % faster  |
| sparse-term shape (avg 2.90 B/varint)                  | 9.6–10.2 ns | **8.0–9.2 ns** | 13 % faster |

The word path alone was *slower* on the first shape (7.5–8.5 ns): with nine out
of ten values one byte long, the byte loop is a load, a test and a store, while
the wide path pays for the load, the mask, `ctz` and eight shifts. The fix is
the same lesson as the block header: let the common case skip the machinery —
the first byte decides, and only multi-byte values take the wide path.

End-to-end this is neutral: `make varint-bench` reports the codec gain, while
the real-corpus query rows and build wall time stay inside noise (varint decode
is ~8 % of query self time there, and most values are one byte). Kept as a
measured non-negative change whose gain grows with value width, which is exactly
the sparse-term case.

Receipts: `bench/compare/comparison-receipt.json`,
`bench/compare/comparison-realq-receipt.json` (unchanged digest `9fd7…`).

## Round 37 (FOR unpack, eight values per load)

`make for-widths` shows where the decoder actually spends its time: gap streams
pick 3–4 bits on the synthetic corpus and 1–10 on real headers (peak 8), tf
streams pick 0–2 and 0–6 respectively. Since eight values of width ≤ 8 occupy
exactly `width` bytes, one 64-bit load can produce eight values with no
accumulator refill, and a width-specific body makes every shift a compile-time
constant.

| Measurement              | Before       | After            |
| ------------------------ | -----------: | ---------------: |
| synthetic `term_99`      | 27.5–33.3 µs | **23.8–24.4 µs** |
| synthetic two-token AND  | 243–275 µs   | **209–226 µs**   |
| real `unsigned` (df 558) | 10.6–11.4 µs | **9.2–9.7 µs**   |
| real `struct file` AND   | 33.9–36.2 µs | **28.8–30.1 µs** |

Aligned ratios after this round: synthetic 3.32× / 2.96× / 3.30× on single
tokens and 1.26× on the AND; real headers 1.32× / 1.66× / 2.88× and **1.51×** on
the AND. Digest `9fd7…` unchanged, oracle gate green on both corpora, four seeds
green.

## Round 38 (robustness and concurrency gates)

Speed claims are only worth what happens when a file is not perfect. Two gates
were added to `tests/dst.c`, and the first one immediately found a crash:

| Gate                      | What it does                                                                                                          | What it found                                                                                             |
| ------------------------- | --------------------------------------------------------------------------------------------------------------------- | --------------------------------------------------------------------------------------------------------- |
| `test_reader_robustness`  | 200 variants of a valid index: 1–4 random byte flips, and truncations; each opens lean (no CRC) and runs four queries | a corrupted term directory could steer `post_off`/`post_len` past the mapping and **segfault** the reader |
| `test_concurrent_readers` | one reader, four threads, one scratch each, 200 searches per thread; results must equal the single-threaded run       | passed once the crash was fixed                                                                           |

The fix is structural validation where the corruption enters: a lean open now
checks that DOCS can hold `doc_count` entries and TERM is non-empty, and every
resolved term is clamped to its POST/POSI sections (posting range inside POST,
inline terms bounded by the inline limit, blocked terms consistent with their
payload size, occurrence base inside POSI). A damaged file then produces
`PIDX_ERR_FORMAT` instead of a fault.

Nothing about the valid path changed: digest `9fd7…`, oracle gate green on both
corpora, four seeds green, aligned medians unchanged (`unsigned` 9.2 µs, real
AND 28.3 µs, synthetic p50 0.0281 ms).
