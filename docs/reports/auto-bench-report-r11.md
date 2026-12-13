# Auto Bench: pidx-perf-loop

## Verdict

`candidate-r11` wins with score 100.000, ahead of `baseline-v120` by 4.717%.

## Evidence identity

| Field | Value |
| --- | --- |
| Manifest SHA-256 | `4f4a17730a1ea489c14d1f98489ebcad8884c1c09e12217794b4f159ee229927` |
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
| `baseline-v120` | true | 95.495180 | 1067.919874 | 0.980289 | 547.324219 | 3.130280 | 25.074219 | - | 2.428900 | 0.000000 |
| `candidate-r11` | true | 100.000000 | 1118.297150 | 0.981865 | 547.328125 | 3.108770 | 25.074219 | - | 1.540700 | 0.000000 |

## Findings

### pidx v0.12.0 baseline (a9d3563) + scaled harness

- Revision: `a9d3563a3ab7c700d29acb4f7188fcc6af36233f`
- Runtime: `gcc 12.2.0 -O3`
- Executable: `<workdir>/build/pidx-compare` (`28f70498c44e68bb79de7899be6e6763da96a9f321c99c7de33af1669c13156e`)
- Runtime artifacts: 0 digest-verified files
- Resource alerts: none
- Disqualifications: none

### pidx perf round 11 (per-doc K tables, chunked hash)

- Revision: `c15bf21a64a4573822fb52e35741c8b66b97fd12`
- Runtime: `gcc 12.2.0 -O3`
- Executable: `<workdir>/build/pidx-compare` (`756fcb8e9c5841149ddbff459beb76a6145c8fc29aa6feb9c76b76ee113442e1`)
- Runtime artifacts: 0 digest-verified files
- Resource alerts: none
- Disqualifications: none

## Measurement limits

- `/proc` polling attributes the candidate process group. Processes that live for less than one sampling interval can be undercounted.
- Allocation, wire-byte, latency, and debug-task metrics are emitted by the candidate benchmark and checked against the output contract.
- CPU affinity and NUMA policy are declared evidence. The receipt separately records the applet's observed CPU affinity; the candidate wrapper remains responsible for pinning.
