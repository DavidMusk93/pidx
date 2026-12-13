# perf profile (gprof, same corpus/protocol as compare)

Method: `cc -O2 -pg` build of pidx_compare over the 20k-doc comparison
corpus (build + 3000 searches), `gprof -b` flat profile. perf(1) is not
available in this container (no linux-tools package for the host
kernel); gprof sampling is the documented substitute. Numbers are
CPU seconds under -pg instrumentation (relative shares, not absolute).

## Before (v0.7.0) vs after (v0.8.0 perf iteration)

| Function | Before % | After % | Δ |
| --- | --- | --- | --- |
| pidx_search (self) | 28.4 | 35.6 | share up (total fell) |
| pidx_builder_add_doc | 24.8 | 23.3 | - |
| pack_for | 10.4 | 8.9 | clz bitlength |
| pidx_builder_finish (self) | 9.6 | 6.8 | single-pass norm+pack |
| tok_cmp (qsort cmp) | 7.7 | 7.2 | - |
| unpack_for | 6.4 | 4.1 | noccs skip |
| cursor_decode (self) | 3.2 | 4.1 | share up (total fell) |
| px_get_u32le | 3.0 | 2.0 | fewer header walks |
| **Total CPU** | **6.91 s** | **5.42 s** | **-22%** |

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
