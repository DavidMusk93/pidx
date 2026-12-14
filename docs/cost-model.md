# Cost model: what an inverted index has to pay, and what we pay

Every index is a set of choices about *where* to spend bits and cycles. This
page states the lower bound for the pidx data model, derives it from the
shipped artifact rather than from opinion, and lists the gap that each
remaining frontier item can close. Measurements: `make cost-model` and
`make build-mem` on the 20 000-doc / 69 MB comparison corpus.

## 1. The information a code index actually carries

For one term with document frequency `df` over `N` docs, the doc set is one of
`C(N, df)` possibilities, so it costs at least `log2 C(N, df)` bits — no
encoding can do better. The same argument applies per posting to the term
frequency (`H(tf | term)`, measured empirically) and to positions (`log2 C(L, k)`
for `k` occurrences inside a document of `L` tokens).

| Quantity         | Bound                       | Why                                        |
| ---------------- | --------------------------- | ------------------------------------------ |
| doc ids          | `Σ_terms log2 C(N, df_t)`   | a doc set is one choice among `C(N, df_t)` |
| term frequencies | `Σ_terms df_t · H(tf \| t)` | empirical entropy, per term                |
| positions        | `Σ_postings log2 C(L_d, k)` | `k` occurrences among `L_d` token slots    |

These are bounds for the *same data*: they do not assume a codec. Anything a
format spends above them is encoding overhead, and anything it cannot reach is
the price of random access (block headers, restart tables, alignment).

## 2. What pidx pays today

`make cost-model` (v0.26.0, `build/pidx-cost-model <index> <corpus_bytes>`):

```text
terms=1249 postings=8342186 occ_pairs=10840535
bytes  TERM=0.02 POST=9.37 POSI=12.98 LIDX=0.08 DOCS=0.38 STRN=0.25 total=23.08 MiB
ideal  docid=2.71 tf=0.90 occ=11.20 total=14.81 MiB (14.89 bits/posting)
ratio  postings section vs ideal = 1.54x (POST+POSI 22.35 MiB vs 14.81 MiB)
```

Two derived fields have been removed so far. v0.28.0 dropped the stored
occurrence count (always `min(tf, PX_OCC_STORE_CAP)`): 2.64 MiB. v0.29.0
dropped the stored line numbers and added LIDX, the per-doc line transitions
their values are derived from: POSI 15.45 → 12.98 MiB, LIDX 0.08 MiB on this
corpus (its docs are nearly single-line; real code carries one transition per
line, which is still far below one number per occurrence).

| Stream                     | Spent        | Bound     | Overhead | Where it goes                                                                                                    |
| -------------------------- | -----------: | --------: | -------: | ---------------------------------------------------------------------------------------------------------------- |
| doc ids + tf (POST, v0.28) | 10.86 MiB    | 3.61 MiB  | 3.0×     | FOR width is chosen per 64-posting block from the block maximum; one large `tf` in a block widens all 64 entries |
| ~~nocc stream~~            | ~~2.64 MiB~~ | 0         | —        | removed: it is `min(tf, PX_OCC_STORE_CAP)` by construction                                                       |
| positions (POSI)           | 15.45 MiB    | 11.20 MiB | 1.38×    | each occurrence stores a token sequence **and** a line number, but the line is a function of the sequence        |
| directory / docs / strings | 0.65 MiB     | —         | —        | fixed per-term and per-doc metadata                                                                              |

Two conclusions follow directly, and neither needed a benchmark:

1. **POSI stores redundant information.** A line number is derivable from the
   token sequence plus a per-document line-start table. Storing it costs about
   half of POSI; a line-start table for 20 000 docs is ~1.6 MiB.
2. **POST is quantized, not encoded.** Block-uniform FOR bit width is a random
   access choice: it lets a block decode without a table. Its price is that the
   widest entry sets the cost for 64 postings. Splitting `nocc` out of the POST
   payload and coding it as its own stream is the cheap first step.

## 3. What the same model says about speed

Query cost is not "one number": a query touches a bounded slice of these
bytes. The bound is the postings of the driving (rarest) term plus the blocks it
forces open in the others; every byte read costs decode time at roughly 1 bit
per cycle for FOR unpacking.

| Class                  | Work now                                 | Work bound                               | Latency    | Bound-limited by                                |
| ---------------------- | ---------------------------------------- | ---------------------------------------- | ---------: | ----------------------------------------------- |
| single token, df 6.6 k | 28 of 104 blocks decoded, 1 792 postings | the blocks holding the top-k competitors | 37–53 µs   | block-header skipping (already 71–83 % skipped) |
| two-token AND          | 6 561 driver postings + 207 blocks       | driver postings + overlap verification   | 246–262 µs | memorialized by A2; now at parity               |
| build                  | 55.8 MiB peak, 5.4 s                     | encoded bytes ≈ 31 MB                    | —          | block-at-a-time encoding (done)                 |

So the remaining engine work is not "make it faster": it is "spend fewer bits
per posting, then the decode cost follows". That is why A5 (index size) is now
the frontier, and why A6 (parallelism) and A7 (decode throughput) come after.

## 4. Frontier items, priced by the model

| #   | Change                                                                                              | Modelled saving                                                                      | Risk                                                                                           |
| --- | --------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------ | ---------------------------------------------------------------------------------------------- |
| A5a | **done in v0.29.0**: line numbers derived from a per-doc line-transition table                      | POSI 15.45 → 12.98 MiB, LIDX +0.08 MiB (synthetic) / +0.50 MiB (real headers corpus) | matches the model in direction, not in size: the saving depends on how many lines a corpus has |
| A5b | **done in v0.28.0**: `nocc` was not moved to its own stream but removed — it is derivable from `tf` | POST 13.50 → 10.86 MiB (measured)                                                    | none: fewer streams, fewer decodes                                                             |
| A5c | per-stream bit width heuristics (split hot/cold within a block)                                     | POST −1…2 MiB                                                                        | more headers, slower random access                                                             |
| A6  | intra-query parallelism                                                                             | latency ÷ cores at 4 threads                                                         | coordination; no format change                                                                 |
| A7  | decode throughput (unpack in 128-bit lanes)                                                         | up to 1.3× on decode-heavy queries                                                   | share of decode is 13 % of self time                                                           |

Target after A5a+A5b: index ≈ 20–22 MB against tantivy's 22.1 MB, i.e. we stop
being larger than the competitor while keeping a smaller builder footprint.

## 5. What this model refuses to claim

- It does not prove a codec exists that reaches the bound while keeping random
  access; block headers and restart tables are the admission price.
- It measures this corpus only. Real code corpora have different `df`
  distributions and far longer documents; re-run `make cost-model` there.
- It says nothing about *time* limits: latency is bounded by work × per-byte
  cost, and per-byte cost is a property of the CPU and the unpack loop.

## 6. Real-corpus check (2100 C headers, 10.6 MiB)

The same model on a dictionary-heavy real corpus shows where the remaining
weight is:

| Stream               | Bytes    | Share |
| -------------------- | -------: | ----: |
| TERM (139 991 terms) | 3.43 MiB | 49 %  |
| POST                 | 1.76 MiB | 25 %  |
| POSI                 | 1.18 MiB | 17 %  |
| LIDX                 | 0.50 MiB | 7 %   |
| DOCS + STRN          | 0.06 MiB | 1 %   |

Two conclusions the synthetic corpus could not give: first, on real code the
term dictionary is the largest section, not the postings; second, the builder's
per-term bookkeeping (one open block plus a small posting list per term) is
what dominates build memory there — 111 MiB peak for a 10.6 MiB corpus, versus
39 MiB for the 69 MiB synthetic one. That per-term overhead is the next
measured item, not a guess.

## 7. A4b: where build memory really goes on a dictionary-heavy corpus

`make build-mem` on the 140k-term corpus peaks at 110.5 MiB while the builder's
live structures sum to about 30 MiB:

| Structure                                     | Live bytes    | Note                                               |
| --------------------------------------------- | ------------: | -------------------------------------------------- |
| term hash table (262 144 slots)               | 13.9 MiB      | `sizeof(bterm_t)` per slot, cleared slots included |
| per-term posting slots (`small`)              | 10.4 MiB      | payload only; every term owns a heap block         |
| block accumulators (3 232 terms with df > 16) | 4.7 MiB       | one open block per such term                       |
| encoded POST/POSI buffers                     | 1.3 MiB       | capacity, not content                              |
| **measured peak**                             | **110.5 MiB** |                                                    |

The gap between live bytes and peak is allocator overhead plus fragmentation:
~140k term strings and ~140k small posting arrays are allocated, reallocated
(two to four to eight slots) and freed one by one. Two attempts at this item
were measured and only one survived:

| Attempt                                       | Real corpus peak | Verdict                                                                                           |
| --------------------------------------------- | ---------------: | ------------------------------------------------------------------------------------------------- |
| v0.29 baseline                                | 111.2 MiB        | reference                                                                                         |
| raw varint stream per term (no posting array) | 129.8 MiB        | **rejected**: one heap block per term plus growth churn cost more than the structures it replaced |
| accumulator drops the per-posting count array | 110.5 MiB        | kept (smaller live bytes, simpler)                                                                |

The fix this model points at is a pooled term store, not another local tweak:
one arena for term strings, one arena for posting slots, and a table of offsets
instead of per-term heap pointers. **Implemented**: term strings live in
never-moving 64 KiB chunks, posting slots and their occurrence pairs in one
geometric arena, and the hash-table entry shrank from 104 to 48 bytes by moving
the two block buffers into a side array.

| Measurement (140k-term corpus) | Before    | After                 |
| ------------------------------ | --------: | --------------------: |
| build peak RSS                 | 110.5 MiB | **61.7 MiB**          |
| build wall time                | 1.7 s     | 0.80–0.85 s           |
| index bytes                    | 7 274 204 | 7 274 204 (identical) |

The synthetic corpus is unchanged in bytes and in the same range in time
(4.7–6.1 s), so the win is specific to dictionary-heavy corpora — which is the
whole point: the per-term cost no longer scales with term count.

Three dangling-pointer bugs were found on the way, all the same class: an arena
that reallocates invalidates any pointer into it, so term strings must be
chunked (never moved), posting slots referenced by offset, and a slot pointer
taken only after its occurrence bytes have been appended.

## 8. POST byte breakdown, and the v7 header cut

`pidx_post_breakdown()` splits the POST section so the next encoding step is
priced rather than guessed (comparison corpus):

| Part                           | Before v7            | After v7                 | Share of POST |
| ------------------------------ | -------------------: | -----------------------: | ------------: |
| block headers (130 946 blocks) | 3.50 MiB (28 B each) | **2.00 MiB (16 B each)** | 21 %          |
| docid gap streams              | 4.71 MiB             | 4.71 MiB                 | 50 %          |
| tf streams                     | 2.66 MiB             | 2.66 MiB                 | 28 %          |

The header was the single largest cut available without touching the decoders:
the per-block posting count is `min(64, df - 64·block)` — derived — and the
stored max tf had no reader at all. Aligned query medians did not regress
(`term_99` 1.90×, `term100` 3.29×, `term_3` 3.14×, `term_999` 2.17×, AND 1.04×)
and the auto-bench p999 improved from 0.45 ms to 0.44 ms.

### 8.1 Exception coding, corrected: the encoder already does it

An earlier version of this section claimed exception coding was 8.5 % worse.
That was a **model error, not a measurement**: the probe assumed one bitmap
plus 32-bit escapes, while `pack_for` has always chosen, per 64-value stream,
a bit width and an exception list with varint deltas. So the alternative being
priced was strictly worse than what already ships.

What the probe did expose is the real overhead: every stream paid a 9-byte
header (`u32 min`, `u8 width`, `u32 exception count`), and a block carries
three such streams (gaps, tfs, occurrences). At 130 946 blocks that is 3.4 MiB
of fixed overhead. The probe itself was then rewritten to mirror `pack_for`
byte-for-byte and to *self-check*: it re-derives each stream's cost and
compares it with the bytes actually consumed, exiting non-zero if any stream
disagrees. On the comparison corpus it reproduces all 261 892 streams, and the
honest headroom is **1.6 %** — the encoder's width choice is already within
2 % of the best per-block choice, so these streams are done.

v0.32.0 replaces it with a varint minimum, a byte width and a varint exception
count (2–4 bytes), which took the index from 24.20 MB to **21.84 MB**
(9.7 %): POST 9.37 → 7.87 MiB, POSI 12.98 → 12.23 MiB, ranking digest
unchanged, aligned query medians unchanged, and the auto-bench p999 improved
from 0.44 ms to 0.38 ms.

The distance to the entropy bound is now 1.41× (22.15 MiB spent on
POST+POSI+headers versus 14.81 MiB carried). The next structural candidate is
still an Elias-Fano style docid directory, because the docid streams spend
~4 bits per posting where the data carries 2.6.

### 8.2 Elias-Fano is rejected by the model, for a specific reason

The gap streams spend about 3.8 bits per posting while the doc-set bound is 2.6,
which looked like the largest remaining gap. `make ef-headroom` prices the
alternative against the shipped bytes, including the pointers random access
needs (32 bits per 64-posting block):

| Corpus                         | Gap streams | EF payload | + block pointers | Net saving |
| ------------------------------ | ----------: | ---------: | ---------------: | ---------: |
| comparison (8.3 M postings)    | 3.96 MiB    | 3.47 MiB   | 0.50 MiB         | **-0.2 %** |
| real headers (0.51 M postings) | 0.21 MiB    | 0.19 MiB   | 0.02 MiB         | **-1.8 %** |

Two things kill it. First, the bound it was compared against (`log2 C(N, df)`) is
only reachable for a *contiguous* whole-term docid stream; block-level random
access to a 64-posting window needs a pointer per block, which is about half a
bit per posting — the same order as the remaining slack. Second, the current
encoder is already close: per-block FOR with a width-plus-exceptions choice sits
within 1.6 % of the best per-block width (measured in §8.1).

So the docid streams are done for this structure. Further size work would have
to change the structure — larger blocks (fewer pointers, coarser skipping) or a
term-contiguous layout with a separate skip index — and both trade query latency
for bytes, which the aligned gates would have to price first.
