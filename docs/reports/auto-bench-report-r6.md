# Auto Bench: pidx-perf-loop

## Verdict

No decision is justified by this run.

- at least two eligible candidates are required; observed 1

## Evidence identity

| Field | Value |
| --- | --- |
| Manifest SHA-256 | `e84b265549c8a1ae4af56b893ca144d5c1789914495283d3dc4c715b19cb133d` |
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
| `baseline-v090` | true | 100.000000 | 430.438360 | 0.983570 | 544.597656 | 2.031614 | 25.074219 | - | 1.670400 | 0.000000 |
| `candidate-r6` | false | - | - | - | - | - | - | - | - | - |

## Findings

### pidx v0.9.0 baseline (9186e8c)

- Revision: `9186e8ce421fbfdbe770ef0e89005280095f3eea`
- Runtime: `gcc 12.2.0 -O3`
- Executable: `<workdir>/build/pidx-compare` (`37709c53d81f767d84a318b65e4571cfaafeb4f32614f6ab8aca76a607a91ef8`)
- Runtime artifacts: 0 digest-verified files
- Resource alerts: none
- Disqualifications: none

### pidx perf round 6 (WAND pivot advancement)

- Revision: `f56e734cb486a4b5b2e5e106457e88601175c8ef`
- Runtime: `gcc 12.2.0 -O3`
- Executable: `<workdir>/build/pidx-compare` (`765eb51bca3e8ba78aadc5200459a0adec8a1b6793c7c9ca3b33e59e72618716`)
- Runtime artifacts: 0 digest-verified files
- Resource alerts: none
- Disqualifications: result digest does not match the correctness oracle

## Measurement limits

- `/proc` polling attributes the candidate process group. Processes that live for less than one sampling interval can be undercounted.
- Allocation, wire-byte, latency, and debug-task metrics are emitted by the candidate benchmark and checked against the output contract.
- CPU affinity and NUMA policy are declared evidence. The receipt separately records the applet's observed CPU affinity; the candidate wrapper remains responsible for pinning.
