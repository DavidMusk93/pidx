# Auto Bench: pidx-perf-loop

## Verdict

`candidate-r20` wins with score 100.000, ahead of `baseline-v180` by 29.070%.

## Evidence identity

| Field | Value |
| --- | --- |
| Manifest SHA-256 | `fbab289847d1217ab895e63abeea4975c796443ab4c863ee4d9242793eb5f838` |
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
| `baseline-v180` | true | 77.477068 | 793.215335 | 0.849269 | 563.625000 | 3.853732 | 101.449219 | - | 2.370000 | 0.000000 |
| `candidate-r20` | true | 100.000000 | 1023.806597 | 0.881156 | 563.027344 | 3.477793 | 61.558594 | - | 1.603700 | 0.000000 |

## Findings

### pidx v0.18.0 baseline (c0a7b3d)

- Revision: `c0a7b3daf5a48c21baffdff5b180f6e3951b5c4c`
- Runtime: `gcc 12.2.0 -O3`
- Executable: `<workdir>/build/pidx-compare` (`5077bf42849953c0b3d665fb11819690f8385298831d8040efe05df9d2b37291`)
- Runtime artifacts: 0 digest-verified files
- Resource alerts: none
- Disqualifications: none

### pidx round 20 (dictionary restart points)

- Revision: `72960ebc5f97c81447525a6b8f5543d202a2dc87`
- Runtime: `gcc 12.2.0 -O3`
- Executable: `<workdir>/build/pidx-compare` (`00e98ad0f2ec6e46328a08156076182a8052d6401cd196210b96de88fa66f9d8`)
- Runtime artifacts: 0 digest-verified files
- Resource alerts: none
- Disqualifications: none

## Measurement limits

- `/proc` polling attributes the candidate process group. Processes that live for less than one sampling interval can be undercounted.
- Allocation, wire-byte, latency, and debug-task metrics are emitted by the candidate benchmark and checked against the output contract.
- CPU affinity and NUMA policy are declared evidence. The receipt separately records the applet's observed CPU affinity; the candidate wrapper remains responsible for pinning.
