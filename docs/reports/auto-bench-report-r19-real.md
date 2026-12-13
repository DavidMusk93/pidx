# Auto Bench: pidx-perf-loop-real

## Verdict

`candidate-r19` wins with score 100.000, ahead of `baseline-v180` by 6.437%.

## Evidence identity

| Field | Value |
| --- | --- |
| Manifest SHA-256 | `f547a5b16686c329b651236dc1be1dedfe3877871765aa9e258903ec08f93266` |
| Scoring model | `resource-value-v1` |
| Measurement | `linux-procfs-process-group-sampled-wait4-io-v1` |
| Host | `benchmark-host` |
| Kernel | `6.1.0-54-amd64` |
| CPU affinity (observed) | `0-3` |
| Workload | 24000 searches operations; concurrency 1; connections 0; TLS false |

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
| `baseline-v180` | true | 93.952298 | 23490.009140 | 0.938651 | 56.367188 | 0.040097 | 5.242188 | - | 0.058500 | 0.000000 |
| `candidate-r19` | true | 100.000000 | 25002.059076 | 0.927160 | 56.359375 | 0.035409 | 5.242188 | - | 0.053700 | 0.000000 |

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
