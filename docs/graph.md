# Decision: graph is a sibling library, not a section of the index

Question: should graph analysis (imports, calls, co-change) live inside
the inverted-index library, or in a separate graph store?

## Decision

Separate library (`pgraph`, this repo), shared format family and
docid space, integrated at the *ingestion pipeline* level — not inside
the index.

```text
+--------------------------------------------------------------+
| one ingestion pass (e.g. ogit's ls-tree + cat-file)          |
| assigns docids by sorted path, once                          |
+--------------------------------------------------------------+
                          |
              +-----------+-----------+
              v                       v
+--------------------------+  +------------------------------+
| pidx builder             |  | graph builder (intel pass)   |
| tokens + payload per doc |  | edges per doc / per symbol   |
+------------+-------------+  +---------------+--------------+
             v                              v
+--------------------------+  +------------------------------+
| .pidx snapshot           |  | .pgr snapshot (CSR + CSC)    |
| ranked retrieval: top-k, |  | traversal: neighbors in/out, |
| lines, doc store         |  | degrees, reachability        |
+--------------------------+  +------------------------------+
             ^                              ^
             +-----------+   +--------------+
                         |   |
                   application (ogit):
                   same docid space on both sides,
                   no cross-library calls needed
```

## Why separate

| Dimension         | Inverted index                                | Graph                                                           |
| ----------------- | --------------------------------------------- | --------------------------------------------------------------- |
| Access pattern    | Ranked AND + top-k with score bounds          | Neighbor walks, reachability, degree stats                      |
| Layout            | Delta-varint postings blocks                  | Flat CSR/CSC arrays (u64 offsets, u32 edges)                    |
| Update shape      | Immutable snapshot per commit; segment merges | Edge deltas are natural; whole-CSR rebuild is the v1 compromise |
| Node identity     | Documents                                     | Documents *or* symbols (two different node spaces!)             |
| Failure isolation | CRC mismatch kills search                     | Should not kill search, and vice versa                          |

The node-identity row is decisive for ogit: the import graph is
doc→doc, but a call graph is symbol→symbol. Folding traversal into the
index library would force one library to own two node spaces, two
layouts, and two query engines. Composition achieves the same product
surface:

| ogit feature                        | Served by                                     |
| ----------------------------------- | --------------------------------------------- |
| Code search                         | pidx over documents                           |
| Definition lookup                   | pidx over symbol names (exact-term index)     |
| References                          | pidx term search + line positions             |
| Import graph / deps / reverse deps  | pgraph CSR/CSC over docids                    |
| Co-change                           | pgraph over docids with commit-window weights |
| Call graph (future, needs AST pass) | pgraph over symbol ids from a symbol table    |

## What stays shared

- Wire conventions (header, section directory, CRC32C, mmap reader).
- The `common` module (CRC, varints, writer).
- Docid assignment: the ingestion pipeline owns it, sorted-path order,
  and both builders must use it. ogit builds `.pidx` and `.pgr`
  snapshots keyed by the same commit SHA.
- Release/build machinery (one `make release`, two static libs).

## When this decision should be revisited

If profiling shows the two formats' readers/ writers dominating ingest
time, or if a future storage engine owns both (e.g. one segmented
store with posting and adjacency segments under a single manifest),
merge at that layer — as a store, not as a query-engine coupling.
