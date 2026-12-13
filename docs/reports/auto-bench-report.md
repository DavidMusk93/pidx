# Auto Bench: pidx-perf-loop

## Verdict

`candidate-perf` wins with score 100.000, ahead of `baseline-v070` by 3.146%.

## Evidence identity

| Field | Value |
| --- | --- |
| Manifest SHA-256 | `690694bf29568778f6f8e47229e8ad5ee0f5962954df431d403ac5922c2cbd89` |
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
| `baseline-v070` | true | 96.950255 | 277.217891 | 0.980413 | 546.535156 | 3.196127 | 25.074219 | - | 3.994300 | 0.000000 |
| `candidate-perf` | true | 100.000000 | 285.938279 | 0.977909 | 546.589844 | 3.211408 | 25.074219 | - | 1.760600 | 0.000000 |

## Findings

### pidx v0.7.0 baseline (40e55bf)

- Revision: `40e55bfeea52c164da51c9d0d167083b8d355f42`
- Runtime: `gcc 12.2.0 -O3`
- Executable: `<workdir>/build/pidx-compare` (`9a378779aebec5a78f99b294ff7209803ac2ba999ba7b350509819378dd09e29`)
- Runtime artifacts: 0 digest-verified files
- Resource alerts: none
- Disqualifications: none

### pidx perf iteration (noccs-skip, clz, gated checks, single-pass pack)

- Revision: `f6e57a01d37bfaef1f88a1653add61d9d20b934f`
- Runtime: `gcc 12.2.0 -O3`
- Executable: `<workdir>/build/pidx-compare` (`c070982f0ce915f81176d7d77af1e0bac506c24ce4d1559d7b1d1d0ad8d904fa`)
- Runtime artifacts: 0 digest-verified files
- Resource alerts: none
- Disqualifications: none

## Measurement limits

- `/proc` polling attributes the candidate process group. Processes that live for less than one sampling interval can be undercounted.
- Allocation, wire-byte, latency, and debug-task metrics are emitted by the candidate benchmark and checked against the output contract.
- CPU affinity and NUMA policy are declared evidence. The receipt separately records the applet's observed CPU affinity; the candidate wrapper remains responsible for pinning.
