# Auto Bench: pidx-perf-loop

## Verdict

`candidate-r12` wins with score 100.000, ahead of `baseline-v140` by 9.454%.

## Evidence identity

| Field | Value |
| --- | --- |
| Manifest SHA-256 | `0c18e4a1a068def79b48ca91765cc05c34e6b40e0223f6762ea4ddb8842c8cc9` |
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
| `baseline-v140` | true | 91.362937 | 1093.733928 | 0.985819 | 547.375000 | 3.191825 | 25.074219 | - | 1.378000 | 0.000000 |
| `candidate-r12` | true | 100.000000 | 1197.130876 | 0.980051 | 547.332031 | 3.042449 | 29.609375 | - | 1.345800 | 0.000000 |

## Findings

### pidx v0.14.0 baseline (0a1cc7e)

- Revision: `0a1cc7e2cc4aa5cee91aa64ecf898b283954fadc`
- Runtime: `gcc 12.2.0 -O3`
- Executable: `<workdir>/build/pidx-compare` (`1ce5fffc6d413454aa59533d4d2162eac7e7b6f8a3ad7a9e704fb819cabdde71`)
- Runtime artifacts: 0 digest-verified files
- Resource alerts: none
- Disqualifications: none

### pidx perf round 12 (block size 64)

- Revision: `88ae8e824cf90e8cb52b063d7c45f96c84694cec`
- Runtime: `gcc 12.2.0 -O3`
- Executable: `<workdir>/build/pidx-compare` (`861ac61f9a1095cd3a4c0e9ad7044e8f7ad1b625d6639ffdffb4f2b9bc94c8ec`)
- Runtime artifacts: 0 digest-verified files
- Resource alerts: none
- Disqualifications: none

## Measurement limits

- `/proc` polling attributes the candidate process group. Processes that live for less than one sampling interval can be undercounted.
- Allocation, wire-byte, latency, and debug-task metrics are emitted by the candidate benchmark and checked against the output contract.
- CPU affinity and NUMA policy are declared evidence. The receipt separately records the applet's observed CPU affinity; the candidate wrapper remains responsible for pinning.
