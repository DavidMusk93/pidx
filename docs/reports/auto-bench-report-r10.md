# Auto Bench: pidx-perf-loop

## Verdict

`baseline-v120` wins with score 100.000, ahead of `candidate-r10` by 287.049%.

## Evidence identity

| Field | Value |
| --- | --- |
| Manifest SHA-256 | `f1aa7c096831738dcf442650508570fa336b85a7470d2771216a1289b94358b2` |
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
| `baseline-v120` | true | 100.000000 | 1035.368191 | 0.981529 | 547.328125 | 3.392903 | 25.074219 | - | 1.917100 | 0.000000 |
| `candidate-r10` | true | 25.836552 | 267.503439 | 0.993404 | 548.628906 | 9.908621 | 25.074219 | - | 7.347700 | 0.000000 |

## Findings

### pidx v0.12.0 baseline (a9d3563) + scaled harness

- Revision: `a9d3563a3ab7c700d29acb4f7188fcc6af36233f`
- Runtime: `gcc 12.2.0 -O3`
- Executable: `<workdir>/build/pidx-compare` (`28f70498c44e68bb79de7899be6e6763da96a9f321c99c7de33af1669c13156e`)
- Runtime artifacts: 0 digest-verified files
- Resource alerts: none
- Disqualifications: none

### pidx perf round 10 (impact blocks + TA, sound termination)

- Revision: `ed8bdde4e6ae193fe00d4eb688dad8991d940b4b`
- Runtime: `gcc 12.2.0 -O3`
- Executable: `<workdir>/build/pidx-compare` (`1e6635332b2fbea00fb5a374ba2df88a0c2a2483d104f93d24e5a8bef582296b`)
- Runtime artifacts: 0 digest-verified files
- Resource alerts: none
- Disqualifications: none

## Measurement limits

- `/proc` polling attributes the candidate process group. Processes that live for less than one sampling interval can be undercounted.
- Allocation, wire-byte, latency, and debug-task metrics are emitted by the candidate benchmark and checked against the output contract.
- CPU affinity and NUMA policy are declared evidence. The receipt separately records the applet's observed CPU affinity; the candidate wrapper remains responsible for pinning.
