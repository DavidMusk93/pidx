# Auto Bench: pidx-perf-loop

## Verdict

`candidate-r6` wins with score 100.000, ahead of `baseline-v090` by 17.683%.

## Evidence identity

| Field | Value |
| --- | --- |
| Manifest SHA-256 | `a5e5080c18f89ff75577af3965b3b09dc4a530cd47f4136f0bfe50207509d9eb` |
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
| `baseline-v090` | true | 84.973855 | 389.733614 | 0.969138 | 544.625000 | 2.276687 | 25.074219 | - | 1.807300 | 0.000000 |
| `candidate-r6` | true | 100.000000 | 458.651209 | 0.973869 | 547.339844 | 1.936016 | 25.074219 | - | 1.421700 | 0.000000 |

## Findings

### pidx v0.9.0 baseline (9186e8c)

- Revision: `9186e8ce421fbfdbe770ef0e89005280095f3eea`
- Runtime: `gcc 12.2.0 -O3`
- Executable: `<workdir>/build/pidx-compare` (`37709c53d81f767d84a318b65e4571cfaafeb4f32614f6ab8aca76a607a91ef8`)
- Runtime artifacts: 0 digest-verified files
- Resource alerts: none
- Disqualifications: none

### pidx perf round 6 (WAND pivot advancement)

- Revision: `75aa463327a00ceed43847bb525f15ebd696bc16`
- Runtime: `gcc 12.2.0 -O3`
- Executable: `<workdir>/build/pidx-compare` (`be9ae0336c72b2c197eef7644f1adde0fdd9a8ecfbfa9482ea171a0d325f9b3d`)
- Runtime artifacts: 0 digest-verified files
- Resource alerts: none
- Disqualifications: none

## Measurement limits

- `/proc` polling attributes the candidate process group. Processes that live for less than one sampling interval can be undercounted.
- Allocation, wire-byte, latency, and debug-task metrics are emitted by the candidate benchmark and checked against the output contract.
- CPU affinity and NUMA policy are declared evidence. The receipt separately records the applet's observed CPU affinity; the candidate wrapper remains responsible for pinning.
