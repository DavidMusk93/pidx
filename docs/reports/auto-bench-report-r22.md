# Auto Bench: pidx-perf-loop

## Verdict

`candidate-r22` wins with score 100.000, ahead of `baseline-r22` by 5.027%.

## Evidence identity

| Field | Value |
| --- | --- |
| Manifest SHA-256 | `8cfc98f5d7dc98a8b638b3267e3bba009bb9a5bebc8ca5e446cd7cd593b02e2e` |
| Scoring model | `resource-value-v1` |
| Measurement | `linux-procfs-process-group-sampled-wait4-io-v1` |
| Host | `benchmark-host` |
| Kernel | `6.1.0-54-amd64` |
| CPU affinity (observed) | `0-3` |
| Workload | 15000 searches operations; concurrency 1; connections 0; TLS false |

## Resource economics

The score is `100 * performance_index^1.000 * efficiency_index^0.000`. Performance is measured throughput. Efficiency is operations divided by priced CPU seconds, RSS GiB-seconds, and read/write GiB. Correctness, SLO, repeatability, and output completeness are eligibility gates, not score bonuses.

| Resource unit | Price |
| --- | ---: |
| CPU second | 0.000000 |
| RSS GiB-second | 0.000000 |
| Read GiB | 0.000000 |
| Write GiB | 0.000000 |

## Candidate comparison

| Candidate | Eligible | Score | Throughput/s | CPU cores | Peak RSS MiB | RSS GiB-s | I/O MiB | Wire MiB | p99 ms | Cost |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `baseline-r22` | true | 95.213861 | 862.257783 | 0.986325 | 562.757812 | 3.870692 | 29.617188 | - | 1.531500 | 0.000000 |
| `candidate-r22` | true | 100.000000 | 905.601111 | 0.989480 | 563.000000 | 3.673527 | 29.617188 | - | 2.242200 | 0.000000 |

## Findings

### pidx baseline (1af1ff4, oracle gate, no theta gating)

- Revision: `1af1ff4`
- Runtime: `gcc 12.2.0 -O3`
- Executable: `<workdir>/build/pidx-compare` (`e00e0f6267c7f7c55f98ffeaa35895fa2e8e594b4c2f0720ce89bb9e11ca556b`)
- Runtime artifacts: 0 digest-verified files
- Resource alerts: none
- Disqualifications: none

### pidx round 22 (single-term theta gating)

- Revision: `1af1ff4+worktree`
- Runtime: `gcc 12.2.0 -O3`
- Executable: `<workdir>/build/pidx-compare` (`1545dcbc91f69916a7dadf73dc6935a0c3848a222f64a0abe2a5ed161c46e151`)
- Runtime artifacts: 0 digest-verified files
- Resource alerts: none
- Disqualifications: none

## Measurement limits

- `/proc` polling attributes the candidate process group. Processes that live for less than one sampling interval can be undercounted.
- Allocation, wire-byte, latency, and debug-task metrics are emitted by the candidate benchmark and checked against the output contract.
- CPU affinity and NUMA policy are declared evidence. The receipt separately records the applet's observed CPU affinity; the candidate wrapper remains responsible for pinning.
