# Auto Bench: pidx-perf-loop

## Verdict

`candidate-r5` wins with score 100.000, ahead of `baseline-v090` by 3.797%.

## Evidence identity

| Field | Value |
| --- | --- |
| Manifest SHA-256 | `963aa6d18fcf9e74e87963b0a3b0443f3f1d00a1bc2741558253858bf20ebb3d` |
| Scoring model | `resource-value-v1` |
| Measurement | `linux-procfs-process-group-sampled-wait4-io-v1` |
| Host | `benchmark-host` |
| Kernel | `6.1.0-54-amd64` |
| CPU affinity (observed) | `0-3` |
| Workload | 3000 searches operations; concurrency 1; connections 0; TLS false |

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
| `baseline-v090` | true | 96.341901 | 411.037843 | 0.986076 | 544.785156 | 2.141289 | 25.074219 | - | 1.723800 | 0.000000 |
| `candidate-r5` | true | 100.000000 | 426.644939 | 0.990679 | 547.343750 | 1.930172 | 25.074219 | - | 1.673300 | 0.000000 |

## Findings

### pidx v0.9.0 baseline (9186e8c)

- Revision: `9186e8ce421fbfdbe770ef0e89005280095f3eea`
- Runtime: `gcc 12.2.0 -O3`
- Executable: `<workdir>/build/pidx-compare` (`37709c53d81f767d84a318b65e4571cfaafeb4f32614f6ab8aca76a607a91ef8`)
- Runtime artifacts: 0 digest-verified files
- Resource alerts: none
- Disqualifications: none

### pidx perf round 5 (fused loop, blk_total gating, prefetch)

- Revision: `0fa81ad94ba884e2aceaba0bb7b9e05eaf213d52`
- Runtime: `gcc 12.2.0 -O3`
- Executable: `<workdir>/build/pidx-compare` (`72e892eb679bbeef19461ee87e2eb4ecf21be207578a96abee2d1a21dba9b465`)
- Runtime artifacts: 0 digest-verified files
- Resource alerts: none
- Disqualifications: none

## Measurement limits

- `/proc` polling attributes the candidate process group. Processes that live for less than one sampling interval can be undercounted.
- Allocation, wire-byte, latency, and debug-task metrics are emitted by the candidate benchmark and checked against the output contract.
- CPU affinity and NUMA policy are declared evidence. The receipt separately records the applet's observed CPU affinity; the candidate wrapper remains responsible for pinning.
