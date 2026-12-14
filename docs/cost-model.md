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

| Quantity | Bound | Why |
| --- | --- | --- |
| doc ids | `Σ_terms log2 C(N, df_t)` | a doc set is one choice among `C(N, df_t)` |
| term frequencies | `Σ_terms df_t · H(tf | t)` | empirical entropy, per term |
| positions | `Σ_postings log2 C(L_d, k)` | `k` occurrences among `L_d` token slots |

These are bounds for the *same data*: they do not assume a codec. Anything a
format spends above them is encoding overhead, and anything it cannot reach is
the price of random access (block headers, restart tables, alignment).

## 2. What pidx pays today

`make cost-model` (v0.26.0, `build/pidx-cost-model <index> <corpus_bytes>`):

```text
terms=1249 postings=8342186 occ_pairs=10840535
bytes  TERM=0.02 POST=10.86 POSI=15.45 DOCS=0.38 STRN=0.25 total=26.97 MiB
ideal  docid=2.71 tf=0.90 occ=11.20 total=14.81 MiB (14.89 bits/posting)
ratio  postings section vs ideal = 1.78x (POST+POSI 26.31 MiB vs 14.81 MiB)
```

Since v0.28.0 the POST payload carries two streams instead of three: an
occurrence count is always `min(tf, PX_OCC_STORE_CAP)`, so it is derived
rather than stored. That single derived field was 2.64 MiB of the index.

| Stream | Spent | Bound | Overhead | Where it goes |
| --- | ---: | ---: | ---: | --- |
| doc ids + tf (POST, v0.28) | 10.86 MiB | 3.61 MiB | 3.0× | FOR width is chosen per 64-posting block from the block maximum; one large `tf` in a block widens all 64 entries |
| ~~nocc stream~~ | ~~2.64 MiB~~ | 0 | — | removed: it is `min(tf, PX_OCC_STORE_CAP)` by construction |
| positions (POSI) | 15.45 MiB | 11.20 MiB | 1.38× | each occurrence stores a token sequence **and** a line number, but the line is a function of the sequence |
| directory / docs / strings | 0.65 MiB | — | — | fixed per-term and per-doc metadata |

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

| Class | Work now | Work bound | Latency | Bound-limited by |
| --- | --- | --- | ---: | --- |
| single token, df 6.6 k | 28 of 104 blocks decoded, 1 792 postings | the blocks holding the top-k competitors | 37–53 µs | block-header skipping (already 71–83 % skipped) |
| two-token AND | 6 561 driver postings + 207 blocks | driver postings + overlap verification | 246–262 µs | memorialized by A2; now at parity |
| build | 55.8 MiB peak, 5.4 s | encoded bytes ≈ 31 MB | — | block-at-a-time encoding (done) |

So the remaining engine work is not "make it faster": it is "spend fewer bits
per posting, then the decode cost follows". That is why A5 (index size) is now
the frontier, and why A6 (parallelism) and A7 (decode throughput) come after.

## 4. Frontier items, priced by the model

| # | Change | Modelled saving | Risk |
| --- | --- | --- | --- |
| A5a | drop line numbers from POSI; add a per-doc line-start table | POSI 15.45 → ~8.8 MiB, table +1.6 MiB | phrase mode must recompute lines; needs a v6 occurrence codec |
| A5b | **done in v0.28.0**: `nocc` was not moved to its own stream but removed — it is derivable from `tf` | POST 13.50 → 10.86 MiB (measured) | none: fewer streams, fewer decodes |
| A5c | per-stream bit width heuristics (split hot/cold within a block) | POST −1…2 MiB | more headers, slower random access |
| A6 | intra-query parallelism | latency ÷ cores at 4 threads | coordination; no format change |
| A7 | decode throughput (unpack in 128-bit lanes) | up to 1.3× on decode-heavy queries | share of decode is 13 % of self time |

Target after A5a+A5b: index ≈ 20–22 MB against tantivy's 22.1 MB, i.e. we stop
being larger than the competitor while keeping a smaller builder footprint.

## 5. What this model refuses to claim

- It does not prove a codec exists that reaches the bound while keeping random
  access; block headers and restart tables are the admission price.
- It measures this corpus only. Real code corpora have different `df`
  distributions and far longer documents; re-run `make cost-model` there.
- It says nothing about *time* limits: latency is bounded by work × per-byte
  cost, and per-byte cost is a property of the CPU and the unpack loop.
