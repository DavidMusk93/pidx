# Auto Bench: pidx-perf-loop

## Verdict

`candidate-r19` wins with score 100.000, ahead of `baseline-v180` by 6.110%.

## Evidence identity

| Field | Value |
| --- | --- |
| Manifest SHA-256 | `c4bb2f804a3ed4d70dead6b9fee5975fe7dca03b33f22eb336dbb56a46781b9e` |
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
| `baseline-v180` | true | 94.241960 | 1087.117565 | 0.979662 | 563.933594 | 3.270497 | 29.613281 | - | 2.849300 | 0.000000 |
| `candidate-r19` | true | 100.000000 | 1153.538788 | 0.986233 | 564.445312 | 3.161845 | 29.613281 | - | 1.305800 | 0.000000 |

## Findings

### pidx v0.18.0 baseline (c0a7b3d)

- Revision: `c0a7b3daf5a48c21baffdff5b180f6e3951b5c4c`
- Runtime: `gcc 12.2.0 -O3`
- Executable: `<workdir>/build/pidx-compare` (`5077bf42849953c0b3d665fb11819690f8385298831d8040efe05df9d2b37291`)
- Runtime artifacts: 0 digest-verified files
- Resource alerts: none
- Disqualifications: none

### pidx round 19 (seek hoisted out of candidate loop)

- Revision: `24b39eef0fdf8e0c7c83c099170e25240ad045af`
- Runtime: `gcc 12.2.0 -O3`
- Executable: `<workdir>/build/pidx-compare` (`eaede2a5985b97ac62a95efa1626370cf058c2d6c349a43e34ac01041cdb4922`)
- Runtime artifacts: 0 digest-verified files
- Resource alerts: none
- Disqualifications: none

## Measurement limits

- `/proc` polling attributes the candidate process group. Processes that live for less than one sampling interval can be undercounted.
- Allocation, wire-byte, latency, and debug-task metrics are emitted by the candidate benchmark and checked against the output contract.
- CPU affinity and NUMA policy are declared evidence. The receipt separately records the applet's observed CPU affinity; the candidate wrapper remains responsible for pinning.
