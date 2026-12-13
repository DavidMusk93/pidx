# Auto Bench: pidx-perf-loop

## Verdict

`baseline-v180` wins with score 100.000, ahead of `candidate-r17` by 2.349%.

## Evidence identity

| Field | Value |
| --- | --- |
| Manifest SHA-256 | `38663e8034aea9a547e49747e336dc9daa844ed01d1cb0331c0e25f8fc6614f2` |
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
| `baseline-v180` | true | 100.000000 | 1132.484847 | 0.976957 | 564.167969 | 3.187470 | 29.613281 | - | 1.456400 | 0.000000 |
| `candidate-r17` | true | 97.704940 | 1106.493644 | 0.982789 | 563.710938 | 3.247476 | 29.609375 | - | 1.452400 | 0.000000 |

## Findings

### pidx v0.18.0 baseline (c0a7b3d)

- Revision: `c0a7b3daf5a48c21baffdff5b180f6e3951b5c4c`
- Runtime: `gcc 12.2.0 -O3`
- Executable: `<workdir>/build/pidx-compare` (`5077bf42849953c0b3d665fb11819690f8385298831d8040efe05df9d2b37291`)
- Runtime artifacts: 0 digest-verified files
- Resource alerts: none
- Disqualifications: none

### pidx round 17 (compact TERM entries)

- Revision: `278892c2a3ff3f4bdfc1a0211270ffaf83af4b27`
- Runtime: `gcc 12.2.0 -O3`
- Executable: `<workdir>/build/pidx-compare` (`650c72a39fe2194704e2683a1f657be15237194a280e9d9372afa0be4a4466e8`)
- Runtime artifacts: 0 digest-verified files
- Resource alerts: none
- Disqualifications: none

## Measurement limits

- `/proc` polling attributes the candidate process group. Processes that live for less than one sampling interval can be undercounted.
- Allocation, wire-byte, latency, and debug-task metrics are emitted by the candidate benchmark and checked against the output contract.
- CPU affinity and NUMA policy are declared evidence. The receipt separately records the applet's observed CPU affinity; the candidate wrapper remains responsible for pinning.
