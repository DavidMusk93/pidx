# Roadmap: keeping pidx industry-leading (auto-plan style)

Status: active plan. This document follows the flowkit auto-plan/auto-bench
conventions: every frontier item carries a metrics contract (event, unit,
window, denominator), an acceptance gate, and a stop condition. Numbers
are accepted only from identity-bound receipts
(`docs/reports/benchmark-receipt.json`, schema `pidx-bench-receipt.v1`):
git rev, compiler, CPU, corpus seed + content digest, ≥3 rounds,
median + relative MAD stability (gate: relMAD ≤ 0.10).

## Objective

pidx remains the fastest correct open inverted index for its niche
(code search over immutable per-commit snapshots) by measured evidence,
not by claim. "Leading" is re-earned per release against the contracts
below; a regressing receipt blocks the release.

## Metrics contract

| Metric | Event / unit | Window | Denominator |
| --- | --- | --- | --- |
| Build throughput | docs ingested per second, corpus MB/s | full build, 3 rounds | corpus bytes (seeded synthetic, digest-bound) |
| Open latency | `pidx_open` µs (CRC on, suffix lazy) | median of 5 cold opens | index bytes |
| Query latency | top-10 search µs, p50/p95/p99 | 200 iters × 3 rounds | per query class by df bucket |
| Prune effectiveness | blocks skipped / blocks seen | per query (scratch counters) | blocks seen |
| Index ratio | index bytes / corpus bytes | final file | corpus bytes |
| Build memory | builder RSS at peak | full build | corpus bytes |

## Frontier

```text
+--------------------------------------------------------------+
| F1 segmented build + merge (v0.2.0)                          |
+--------------------------------------------------------------+
                          |
                          v
+--------------------------------------------------------------+
| F2 host-async build (ogit background + fallback)             |
+--------------------------------------------------------------+
                          |
                          v
+--------------------------------------------------------------+
| F3 real-corpus A/B vs external engine (auto-bench manifest)  |
+--------------------------------------------------------------+
                          |
                          v
+--------------------------------------------------------------+
| F4 incremental delta segments -> F5 impact ordering          |
+--------------------------------------------------------------+
                          |
                          v
+--------------------------------------------------------------+
| F6 phrase queries on stored positions                        |
+--------------------------------------------------------------+
```

| # | Item | Acceptance gate | Stop condition |
| --- | --- | --- | --- |
| F1 | Segmented builder (`docid_base`) + `pidx_merge`, bounds recomputed | dst oracle equality across segment counts; bench receipt | merge output ever disagrees with single-build oracle |
| F2 | ogit: parallel segment build in background, search serves grep fallback while building | e2e: eventual `pidx-bm25` after trigger; no request blocks on build | fallback ever returns wrong-shape JSON |
| F3 | Real-corpus in-process A/B vs a tantivy-class engine under an auto-bench manifest | winner by predeclared margin on ≥2 corpora, correctness gate first | no justified winner → record and keep current engine |
| F4 | Delta segments per commit + background merge | first-query-after-push latency gate; merge cost amortized | delta read amplification exceeds rebuild cost at measured sizes |
| F5 | Impact-ordered postings with tiered quality | p95 latency at fixed recall@10 vs current | recall regression at equal latency |
| F6 | Phrase queries from stored line positions | oracle equality on phrase corpus | positions insufficient (within-line only) → needs offsets v2 |

## Non-goals

- Beating general-purpose search engines (Lucene class) at their own
  game (facets, fuzzy, analyzers): pidx wins the code-snapshot niche
  (identifier views, line positions, doc-store payloads, tiny binary).
- Online updates inside one snapshot file: snapshots stay immutable;
  incrementality is expressed as segments (F4), never mutation.

## Evidence discipline

- Receipts are immutable once published; a new candidate revision
  requires a new receipt. Rendered tables never recompute metrics.
- Perf/allocator traces are attribution evidence only, never score input.
- Windows, event definitions, and denominators are declared in the
  receipt protocol block before any number is quoted.
