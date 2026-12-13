# Auto Bench: pidx-perf-loop

## Verdict

`candidate-r2` wins with score 100.000, ahead of `baseline-v070` by 38.966%.

## Evidence identity

| Field | Value |
| --- | --- |
| Manifest SHA-256 | `bfafecf4a2349094c1661d3070b3c954b5d7f94e32f641785268d753848a0703` |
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
| `baseline-v070` | true | 71.959891 | 267.320425 | 0.968964 | 546.531250 | 3.371639 | 25.074219 | - | 2.016400 | 0.000000 |
| `candidate-r2` | true | 100.000000 | 371.485311 | 0.968338 | 544.652344 | 2.300160 | 25.074219 | - | 3.012300 | 0.000000 |

## Findings

### pidx v0.7.0 baseline (40e55bf, emit-mode bench)

- Revision: `40e55bfeea52c164da51c9d0d167083b8d355f42`
- Runtime: `gcc 12.2.0 -O3`
- Executable: `<workdir>/build/pidx-compare` (`9a378779aebec5a78f99b294ff7209803ac2ba999ba7b350509819378dd09e29`)
- Runtime artifacts: 0 digest-verified files
- Resource alerts: none
- Disqualifications: none

### pidx perf round 2 (hash grouping, pack reserve)

- Revision: `da59a15b785f7ec5a48adc5480a85ea0ddbeafaa`
- Runtime: `gcc 12.2.0 -O3`
- Executable: `<workdir>/build/pidx-compare` (`ed5a8789d200ff608675a7a6516c0f4c52786e36361dc3280cd71f1aac0da9d2`)
- Runtime artifacts: 0 digest-verified files
- Resource alerts: none
- Disqualifications: none

## Measurement limits

- `/proc` polling attributes the candidate process group. Processes that live for less than one sampling interval can be undercounted.
- Allocation, wire-byte, latency, and debug-task metrics are emitted by the candidate benchmark and checked against the output contract.
- CPU affinity and NUMA policy are declared evidence. The receipt separately records the applet's observed CPU affinity; the candidate wrapper remains responsible for pinning.
