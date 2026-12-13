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
| one .pidx file: STRN | DOCS | POST | TERM | directory | CRC  |
| postings delta-varint, 128-doc blocks with score bounds      |
+--------------------------------------------------------------+
                          |
                          v
+--------------------------------------------------------------+
| reader (mmap): term block binary search, BM25 top-k with     |
| block-max pruning + per-term suffix-max early termination    |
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
  `max tf-norm` bound; single-term queries skip blocks header-only, and
  multi-term queries prune with block-max upper bounds and terminate
  early via per-term suffix maxima built once at open.
- **Positions included.** Each posting stores up to 64 line numbers
  (delta-varint), so hit snippets and `term → lines in doc` lookups are
  index-resident.
- **Doc store payloads.** Per-doc path + caller payload (e.g. line
  previews) stored verbatim in the same file; readers get zero-copy
  slices into the mapping.
- **Companion graph sidecar.** `pgraph` (CSR + CSC, same format family,
  shared docid space) serves import/call/co-change adjacency. See
  [`docs/graph.md`](docs/graph.md) for why it is a separate library.

## Quick start

Build from source (gcc or any C11 compiler):

```sh
make test        # deterministic seeded tests vs brute-force oracles
make test-filc   # same suite under Fil-C (FILCC=path/to/filcc)
make test-cli    # collection CLI smoke test (add/delete/query)
make bench        # emits docs/reports/benchmark-receipt.json
```

Or use the prebuilt release bundle (Zig LLVM / `zig cc`):

```sh
curl -sLO https://github.com/DavidMusk93/pidx/releases/download/v0.1.0/pidx-v0.1.0-linux-x86_64.tar.gz
tar -xzf pidx-v0.1.0-linux-x86_64.tar.gz
cc -O3 your_app.c -Ipidx-v0.23.0-linux-x86_64/include \
   pidx-v0.23.0-linux-x86_64/lib/libpidx.a -lm -pthread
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

| Path | Purpose |
| --- | --- |
| `include/pidx.h`, `include/pgraph.h` | Public APIs |
| `src/pidx.c` | Index builder, mmap reader, BM25/BMW-lite search |
| `src/pgraph.c` | CSR/CSC graph builder + reader |
| `src/common.*` | CRC32C, varints, section-directory wire format |
| `tests/dst.c` | Deterministic tests vs brute-force oracles |
| `bench/bench.c` | Synthetic-corpus benchmark (see `docs/benchmark.md`) |
| `docs/format.md`, `docs/graph.md` | Format spec and the graph-library decision |
| `docs/comparison-tantivy.md` | Same-corpus comparison vs Tantivy 0.22.1 (receipt-rendered) |

Limits (v1): single-segment build holds postings in RAM; build
concurrently with `pidx_builder_new2` segments + `pidx_merge` for
large corpora (segments are merge inputs, not queryable snapshots).
Docids/terms are u32-addressed per file, strings section < 4 GiB,
terms ≤ 64 bytes, ≥ 2 bytes. Suffix-max arrays build lazily per term
on first multi-term query. See `docs/plans/roadmap-industry.md` for
the metrics-gated frontier (delta segments, impact ordering,
real-corpus A/B).

License: MIT.
