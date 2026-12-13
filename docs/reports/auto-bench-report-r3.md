# Auto Bench: pidx-perf-loop

## Verdict

No decision is justified by this run.

- top score margin 1.183% is below required 2.000%

## Evidence identity

| Field | Value |
| --- | --- |
| Manifest SHA-256 | `83604135d056f462f20dd075b2b015ecd000ad55c87b7c5a0c1e19c31dad7af8` |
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
| `baseline-v090` | true | 98.831110 | 419.368318 | 0.987615 | 544.687500 | 2.128671 | 25.074219 | - | 1.704600 | 0.000000 |
| `candidate-r3` | true | 100.000000 | 424.328249 | 0.984665 | 547.304688 | 2.185068 | 25.074219 | - | 1.650700 | 0.000000 |

## Findings

### pidx v0.9.0 baseline (9186e8c)

- Revision: `9186e8ce421fbfdbe770ef0e89005280095f3eea`
- Runtime: `gcc 12.2.0 -O3`
- Executable: `<workdir>/build/pidx-compare` (`37709c53d81f767d84a318b65e4571cfaafeb4f32614f6ab8aca76a607a91ef8`)
- Runtime artifacts: 0 digest-verified files
- Resource alerts: none
- Disqualifications: none

### pidx perf round 3 (lower-once views, gated checks)

- Revision: `2a585cb2f0c257dcafcbc3f17b83a5160029da68`
- Runtime: `gcc 12.2.0 -O3`
- Executable: `<workdir>/build/pidx-compare` (`db53e94813d1d266a90d8e51dde54e47ffb02473f7ac0b4b201a505a953ba234`)
- Runtime artifacts: 0 digest-verified files
- Resource alerts: none
- Disqualifications: none

## Measurement limits

- `/proc` polling attributes the candidate process group. Processes that live for less than one sampling interval can be undercounted.
- Allocation, wire-byte, latency, and debug-task metrics are emitted by the candidate benchmark and checked against the output contract.
- CPU affinity and NUMA policy are declared evidence. The receipt separately records the applet's observed CPU affinity; the candidate wrapper remains responsible for pinning.
