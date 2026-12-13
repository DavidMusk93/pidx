# Auto Bench: pidx-perf-loop

## Verdict

`candidate-r25` wins with score 100.000, ahead of `baseline-v240` by 3.989%.

## Evidence identity

| Field | Value |
| --- | --- |
| Manifest SHA-256 | `3f9bdadeffb5279e740a0b221ebc585ec92738fa9ac3cb4948f56afae5fb595d` |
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
| `baseline-v240` | true | 96.163885 | 1995.093522 | 0.935353 | 564.175781 | 2.261092 | 29.617188 | - | 0.671100 | 0.000000 |
| `candidate-r25` | true | 100.000000 | 2074.680660 | 0.952516 | 563.601562 | 2.303050 | 29.617188 | - | 0.469400 | 0.000000 |

## Findings

### pidx v0.24.0 (docid-merge multi-term)

- Revision: `4603958`
- Runtime: `gcc 12.2.0 -O3`
- Executable: `<workdir>/build/pidx-compare` (`d5c54352bf10381201edd5ce224ab7c89c2dd51f8898aac89c427eb276251bfb`)
- Runtime artifacts: 0 digest-verified files
- Resource alerts: none
- Disqualifications: none

### pidx round 25 (driver intersection, no suffix bound)

- Revision: `4603958+worktree`
- Runtime: `gcc 12.2.0 -O3`
- Executable: `<workdir>/build/pidx-compare` (`7843511638980a64dd18b1ebdbc02998d8bc0eaa42b4689537f1406872afe4a6`)
- Runtime artifacts: 0 digest-verified files
- Resource alerts: none
- Disqualifications: none

## Measurement limits

- `/proc` polling attributes the candidate process group. Processes that live for less than one sampling interval can be undercounted.
- Allocation, wire-byte, latency, and debug-task metrics are emitted by the candidate benchmark and checked against the output contract.
- CPU affinity and NUMA policy are declared evidence. The receipt separately records the applet's observed CPU affinity; the candidate wrapper remains responsible for pinning.
