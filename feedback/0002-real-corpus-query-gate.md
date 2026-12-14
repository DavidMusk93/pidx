---
id: "0002"
title: "Query gates must run on real corpora, not only the synthetic one"
status: done
priority: P1
area: [bench, correctness, docs]
created: 2026-12-14
updated: 2026-12-14
target_gain: "Stop quoting a number that only holds for dense synthetic posting lists"
compat: "No format or API change; adds a second corpus to the aligned comparison"
---

## Summary

Every aligned number up to round 34 came from one corpus: 20 000 synthetic docs
with hot, nearly saturated tokens. Moving the same gate to 2 128 real C headers
(140k terms, df 34–1 197) showed the engine at *parity*, not 3× ahead: on real
code no posting block is skippable (`unsigned`, df 558: 0 of 9 blocks skipped,
558 of 558 postings scored), so the whole difference sat in per-posting cost.

## Architecture / Flow

```text
[synthetic corpus]              [real headers corpus]
  dense posting lists             small df, many terms
        |                                |
        v                                v
  block bounds prune 71-83%       block bounds prune nothing
        |                                |
        v                                v
  ratio vs Rust arm 2-4x          ratio vs Rust arm 0.9-1.1x
        |                                |
        +---------------+----------------+
                        |
                        v
        [per-posting cost becomes the lever]
        [per-doc BM25 K table: 0.90x -> 1.32x on 'unsigned']
```

## Code targets

| File                                          | Change                                                   |
| --------------------------------------------- | -------------------------------------------------------- |
| `bench/compare/run_compare.py`                | takes a corpus directory; unchanged code, new invocation |
| `bench/compare/comparison-realq-receipt.json` | receipt for the real-corpus row set                      |
| `src/pidx.c`                                  | per-document BM25 K table (`ensure_doc_k`)               |
| `README.md`, `docs/benchmark.md`              | both corpora quoted side by side                         |

## Verification gates

| Gate               | Result                                                 |
| ------------------ | ------------------------------------------------------ |
| Alignment gate     | both arms resolved the same raw-token term sets and df |
| Oracle gate        | green on both corpora, digest `9fd7…` unchanged        |
| Aligned medians    | real `unsigned` 13.6 → 10.7 µs, AND 38.4 → 34.8 µs     |
| Sanitizers / seeds | green                                                  |

## Decision log

- **2026-12-14** — the real corpus is now part of the standing comparison. A
  single-corpus claim was not a measurement of the engine, it was a measurement
  of the corpus.
- **2026-12-14** — per-document K table chosen over SIMD scoring: it removes the
  division while keeping float scores bit-identical (the digest is the witness),
  and it needs no target features.
