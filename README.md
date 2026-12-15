# pidx

Segmented inverted index for code search — pure C11, zero dependencies,
in the [fidx](https://github.com/DavidMusk93/fidx) family tradition:
single immutable file per snapshot, 64-byte header + section directory +
trailing CRC32C, mmap reader with zero hot-path allocation.

```text
+--------------------------------------------------------------+
| builder: tokenize (full / snake_case / camelCase views)      |
|          per-doc runs -> hash table -> sorted terms          |
+--------------------------------------------------------------+
                          |
                          v
+--------------------------------------------------------------+
| one .pidx file: STRN | DOCS | POST | POSI | TERM | dir | CRC |
| 64-posting blocks, FOR-packed, one score bound per block     |
+--------------------------------------------------------------+
                          |
                          v
+--------------------------------------------------------------+
| reader (mmap): term-block binary search, BM25 top-k, driver- |
| based AND, header-only block skipping on single-term paths   |
+--------------------------------------------------------------+
```

Highlights:

- **Code-shaped tokenization.** Every identifier emits up to three views
  (`computeMagic` → `computemagic`, `compute`, `magic`;
  `compute_magic` → `compute_magic`, `compute`, `magic`), so identifier
  queries land regardless of the caller's casing convention. ASCII fast
  path, bytes ≥ 0x80 pass through as token bytes. Views are an indexing
  aid: the query path requires the raw token only, because a document that
  contains the token necessarily contains every one of its views, so
  re-requiring or re-scoring them can only add posting work (v0.23.0).
- **Bounded-query top-k.** Posting blocks carry a precomputed
  `max tf-norm` bound. Single-term queries skip blocks header-only
  (71–83 % of blocks on the comparison corpus); multi-term queries drive
  the AND from the rarest list and skip whole blocks of the others by
  header. Two measured non-features: block-max WAND (0.5 % of AND
  candidates are skippable by that bound) and a per-driver-block suffix
  bound (8 % slower) — both removed rather than kept as folklore.
- **Positions included.** Each posting stores up to 16 occurrences as
  (token sequence, line) pairs, FOR-packed in a separate POSI section, so
  hit snippets and `term → lines in doc` lookups are index-resident.
- **Doc store payloads.** Per-doc path + caller payload (e.g. line
  previews) stored verbatim in the same file; readers get zero-copy
  slices into the mapping.
- **One file, seven sections.** `STRN` (paths + payloads), `DOCS` (per-doc
  path/payload spans and token length), `POST` (64-posting blocks), `POSI`
  (occurrence sequences), `LIDX` (per-doc line transitions), `TERM`
  (front-coded dictionary with a restart table every 8 entries), optional
  `DELE`; then a section directory and a trailing CRC32C. A block header is 16
  bytes — first/last docid, the block's `max tf-norm` bound, and two `u16`
  lengths; the postings-per-block count is derived from the term's `df` and the
  block index, so it is not stored. Block payload is two FOR streams (docid
  gaps, term frequencies) with a per-stream width and a varint exception list,
  each stream headed by a varint minimum, a byte width and a varint exception
  count.
- **Derived, never stored.** Occurrence counts are `min(tf, 16)`; line numbers
  follow from the token sequence plus `LIDX`; the block posting count follows
  from `df`. Each of those was worth real bytes (3.4 MiB of stream headers,
  2.6 MiB of counts, 2.5 MiB of line deltas) and none of them was information.
- **What the reader guarantees.** Open is lean (no CRC scan, no dictionary
  walk); a damaged file yields `PIDX_ERR_FORMAT` rather than a fault, because
  every offset resolved from the file is clamped to its own section. Searching
  never exceeds `k` hits, never allocates on the hot path (one scratch per
  thread), and one reader may be shared by threads that each hold their own
  scratch. `pidx_search_reference` exists as the exhaustive oracle those claims
  are checked against.
- **Companion graph sidecar.** `pgraph` (CSR + CSC, same format family,
  shared docid space) serves import/call/co-change adjacency. See
  [`docs/graph.md`](docs/graph.md) for why it is a separate library.

## How it compares (aligned, oracle-gated)

Comparison is treated as a contract, not two stopwatches: both arms must
resolve the same raw-token term set and agree on `df` per term before any
latency ratio is emitted (`bench/compare/run_compare.py`), the pidx arm must
match an exhaustive reference scan on every query
(`pidx_search_reference`, docids *and* float scores), and memory is measured
with both arms streaming the corpus (`make build-mem`, `PIDX_BUILD_ONLY=1`).

Linux x86_64, gcc 12.2.0 `-O3`, tantivy 0.22.1 (1 writer thread),
3 rounds × 1 000 iterations, 3 repeats, medians. **Two corpora, because the
synthetic one flatters pruning**: it has hot saturated tokens, while real C
headers have small document frequencies (34–1 197 here).

| Corpus                                | single token                                                | two-token AND | index size      |
| ------------------------------------- | ----------------------------------------------------------- | ------------- | --------------- |
| synthetic, 20 000 docs / 69 MB        | **1.9–3.1× faster**                                         | 1.01–1.04×    | 21.8 vs 22.1 MB |
| real C headers, 2 128 files / 10.6 MB | 0.9–1.09× (parity), 2.6× on a rare term (`volatile`, df 34) | 1.01×         | 7.09 vs 5.56 MB |

Read the synthetic row as "pruning works when posting lists are dense", and the
real row as "on ordinary code identifiers we are at parity, and the index is
larger because a 140k-term dictionary dominates at this corpus scale".
Receipts: `bench/compare/comparison-receipt.json` and
`bench/compare/comparison-realq-receipt.json`.

| Query class                         | pidx     | tantivy  | ratio            |
| ----------------------------------- | -------: | -------: | ---------------: |
| single token, df 6.6 k (`term_99`)  | 37.9 µs  | 75.2 µs  | **1.98× faster** |
| single token, df 6.6 k (`term100`)  | 40.6 µs  | 76.1 µs  | **1.87× faster** |
| single token, df 15.6 k (`term_3`)  | 50.8 µs  | 156.9 µs | **3.09× faster** |
| single token, df 6.6 k (`term_999`) | 34.2 µs  | 74.6 µs  | **2.18× faster** |
| two-token AND (2 200 hits)          | 263.7 µs | 265.4 µs | **1.01×**        |

| Index / build   | pidx      | tantivy    | ratio               |
| --------------- | --------: | ---------: | ------------------: |
| index size      | 21.8 MB   | 22.1 MB    | **0.99× (smaller)** |
| build wall time | 5.4–5.8 s | 9.0–10.4 s | 0.55×               |
| build peak RSS  | 55.8 MiB  | 80.8 MiB   | 0.69×               |

Where we trail, and why, is stated as a cost model rather than a claim:
[`docs/cost-model.md`](docs/cost-model.md) derives the information-theoretic
bound for this data (14.8 MiB for the postings, i.e. 14.9 bits per posting)
and shows the artifact spends 1.54× that. Three derived fields are already gone:
the occurrence count (v0.28.0, `min(tf, 16)` by construction) and the line
numbers (v0.29.0, derived from a per-doc line-transition table) and the
per-block posting count plus an unread max-tf field in the block header
(v0.31.0, header 28 → 16 bytes), taking the index from 31.0 to 24.2 MB. The docid streams were the last size candidate, and the model closed it: an
Elias-Fano directory reaches 3.47 MiB against the 3.96 MiB the gaps spend, but
block-level random access needs a pointer per block, and that is 0.50 MiB — a
net loss. The remaining bytes are the structure's price for 64-posting random
access, not slack. (Exception
coding is already inside the format: `pack_for` picks a width and an exception
list per 64-value stream.)

### Gates

Every claim above is the output of a gate, and each gate can be run on its own:

| Gate        | Command                               | What it proves                                                                    |
| ----------- | ------------------------------------- | --------------------------------------------------------------------------------- |
| Oracle      | part of `make bench` / `make compare` | the fast path reproduces the exhaustive scan's top-k, docids **and** float scores |
| Alignment   | `make compare`                        | both arms resolved the same terms against the same `df` before any ratio          |
| Stability   | inside both harnesses                 | relMAD ≤ 0.10; an unstable arm yields no ratio                                    |
| Determinism | `make test`                           | four seeds against brute-force oracles, incl. a saturated wide-df fixture         |
| Sanitizers  | `make test-asan`                      | ASan + UBSan + leak checking over the same suite                                  |
| Corruption  | `make test`                           | 200 damaged/truncated variants: no fault, never more than `k` hits                |
| Concurrency | `make test`                           | four threads on one reader reproduce single-threaded results                      |
| Inputs      | `make test`                           | empty files, NUL bytes, over-long identifiers, non-ASCII bytes                    |
| Layout      | `make lint-docs`                      | Markdown tables and ASCII graphs (flowkit `md-lint`)                              |
| Public tree | `make lint-public`                    | no personal/deployment identifiers in tracked files (also a pre-commit hook)      |

The last four were added after the engine was fast, and two of them found real
defects: the corruption gate found a segfault under a lean open, the sanitizer
gate found both a leak on a damaged-file retry path and a `memcpy(dst, NULL, 0)`.

Reproduce: `make compare` (aligned latency + recall), `make build-mem`
(streaming build footprint), `make cost-model` (bytes vs the entropy bound,
currently 1.36× on the postings), `make for-headroom` (is the stream encoding
still leaving anything on the table — answer: 1.6 %), `make lint-docs` (the
Markdown layout gate), `make ef-headroom` (whether an Elias-Fano docid directory
would help — answer: no, the block pointers cost as much as the gain).

Where this stands: single-token queries 1.9–3.1× faster than the Rust arm, a
two-token AND at parity, a 21.8 MB index against its 22.1 MB, a 0.5× build wall
time and a 0.7× build footprint (0.5× on the synthetic corpus). The two axes
still open are the docid directory (Elias-Fano style; the docid streams spend
~3.8 bits per posting where the data carries 2.6) and query-level parallelism,
which is a different lever entirely.

Not claimed: no ratio across a declared semantics change, no ratio from an arm
that fails the stability gate, and no claim that the achieved bits are optimal —
only that the remaining gap is accounted for.

## Explore a snapshot (fe)

`tools/explorer/` is a static, client-side explorer: drop a `.pidx` file in the
browser and read the format back out — the proportional space map, the section
directory, the term dictionary, a term's 64-posting blocks with their chosen FOR
widths and score bounds, and a query trace that reports the engine's own
counters (blocks decoded, postings visited, docs scored) along with the top-k.

```sh
make fe-test                      # fixture + node test: JS parser vs the C engine
python3 tools/explorer/serve.py   # local: http://127.0.0.1:8785/pidx/
make fe-deploy                    # install to /srv/pidx-explorer and restart the unit
```

To run a public instance: install `deploy/pidx-explorer.service` (static
server on 127.0.0.1:8785 under `/srv/pidx-explorer`, `FE_ROOT` overridable)
behind your own tunnel ingress, then `make fe-deploy`. The page's "Load
sample index" button fetches a `demo.pidx` generated by the same fixture the
parity test uses. This repository ships no deployment-specific hostnames,
domains, or paths — `make lint-public` enforces that.

The JavaScript parser is a second implementation of the format, which is exactly
the kind of thing that drifts. `make fe-test` builds a fixture with the C library,
dumps the engine's own answers from `tools/explorer/fixture.c`, and requires the
JS to reproduce df, posting counts, occurrence counts, line monotonicity and every
traced top-k (docids and float scores). Nothing leaves the browser.

Design notes live in [`feedback/`](feedback/) — numbered, one decision per file,
with the verification gates and a decision log (the fidx-family convention).

## Quick start

Build from source (gcc or any C11 compiler):

```sh
make test        # seeded tests vs brute-force oracles, corruption + thread gates
make test-filc   # same suite under Fil-C (FILCC=path/to/filcc)
make test-cli    # collection CLI smoke test (add/delete/query)
make bench        # emits docs/reports/benchmark-receipt.json
make lint-docs    # Markdown layout gate (flowkit md-lint) over hand-written docs
make varint-bench # LEB128 codec microbenchmark (posting-stream shape)
make for-widths   # which FOR bit widths the encoder picks (decoder hot paths)
```

Or use the prebuilt release bundle (Zig LLVM / `zig cc`):

```sh
curl -sLO https://github.com/DavidMusk93/pidx/releases/download/v0.1.0/pidx-v0.1.0-linux-x86_64.tar.gz
tar -xzf pidx-v0.1.0-linux-x86_64.tar.gz
cc -O3 your_app.c -Ipidx-v0.43.0-linux-x86_64/include \
   pidx-v0.43.0-linux-x86_64/lib/libpidx.a -lm -pthread
```

Query modes (`pidx_search_mode`): `bm25` (raw-token AND over the
view-built index, default), `exact` (single-term frequency ranking — the dominant
code-search shape), `phrase` (consecutive raw tokens via stored
token sequences). Deletes: builder tombstone marks + reader
filtering, merge-time compaction, and collection-level incremental
updates via the CLI below.

```c
#include "pidx.h"

pidx_builder *b = pidx_builder_new(0);
pidx_builder_add_doc(b, "src/lib.rs", 10, NULL, 0,
                     text, text_len, NULL);
pidx_builder_finish(b, "repo.pidx"); /* frees b */

int err;
pidx_reader *r = pidx_open("repo.pidx", 0, &err);
pidx_scratch *s = pidx_scratch_new();
pidx_hit hits[10];
uint32_t n = 0;
pidx_search(r, s, "compute_magic", 10, hits, &n);
for (uint32_t i = 0; i < n; i++) {
    const char *path; uint32_t path_len;
    pidx_doc(r, hits[i].docid, &path, &path_len, NULL, NULL, NULL);
    /* ... */
}
```

CLI (in the release bundle as `bin/pidx`):

```sh
pidx init coll && pidx add coll src/*.rs
pidx query coll phrase 5 "pidx_builder_add_doc"
pidx delete coll 7        # tombstone, effective immediately
pidx stats coll && pidx verify coll
```

Threading model: one reader may be shared across threads; each query
needs its own `pidx_scratch`. No globals, no background threads.

## Layout

| Path                                 | Purpose                                                     |
| ------------------------------------ | ----------------------------------------------------------- |
| `include/pidx.h`, `include/pgraph.h` | Public APIs                                                 |
| `src/pidx.c`                         | Index builder, mmap reader, BM25/BMW-lite search            |
| `src/pgraph.c`                       | CSR/CSC graph builder + reader                              |
| `src/common.*`                       | CRC32C, varints, section-directory wire format              |
| `tests/dst.c`                        | Deterministic tests vs brute-force oracles                  |
| `bench/bench.c`                      | Synthetic-corpus benchmark (see `docs/benchmark.md`)        |
| `docs/format.md`, `docs/graph.md`    | Format spec and the graph-library decision                  |
| `docs/comparison-tantivy.md`         | Same-corpus comparison vs Tantivy 0.22.1 (receipt-rendered) |

Limits (v1): single-segment build holds postings in RAM; build
concurrently with `pidx_builder_new2` segments + `pidx_merge` for
large corpora (segments are merge inputs, not queryable snapshots).
Docids/terms are u32-addressed per file, strings section < 4 GiB,
terms ≤ 64 bytes, ≥ 2 bytes. Suffix-max arrays build lazily per term
on first multi-term query. See `docs/plans/roadmap-industry.md` for
the metrics-gated frontier (delta segments, impact ordering,
real-corpus A/B).

License: MIT.
