# Auto Bench: pidx-perf-loop

## Verdict

`baseline-v120` wins with score 100.000, ahead of `candidate-r9` by 7.153%.

## Evidence identity

| Field | Value |
| --- | --- |
| Manifest SHA-256 | `bb27e9e058ac70249dbeac31debd01df5ac52525aaf3aa3c28ccd6e57dc9ee0e` |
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
| `baseline-v120` | true | 100.000000 | 1109.379769 | 0.975292 | 547.332031 | 3.242502 | 25.074219 | - | 2.706100 | 0.000000 |
| `candidate-r9` | true | 93.324131 | 1035.319023 | 0.980941 | 547.308594 | 3.509282 | 25.074219 | - | 1.398000 | 0.000000 |

## Findings

### pidx v0.12.0 baseline (a9d3563) + scaled harness

- Revision: `a9d3563a3ab7c700d29acb4f7188fcc6af36233f`
- Runtime: `gcc 12.2.0 -O3`
- Executable: `<workdir>/build/pidx-compare` (`83da0b2ae7ff0ca63af32f29ffd887ac6b8ddd8bd97d94443feb64e483f536fb`)
- Runtime artifacts: 0 digest-verified files
- Resource alerts: none
- Disqualifications: none

### pidx perf round 8 algorithm + scaled protocol

- Revision: `1a8bd84c73215ce5988fb9072f78293ac618b5ce`
- Runtime: `gcc 12.2.0 -O3`
- Executable: `<workdir>/build/pidx-compare` (`005ce8c0341e312d26629bf7bc8548301f59bac135be3f9be65b9c9cf4db4625`)
- Runtime artifacts: 0 digest-verified files
- Resource alerts: none
- Disqualifications: none

## Measurement limits

- `/proc` polling attributes the candidate process group. Processes that live for less than one sampling interval can be undercounted.
- Allocation, wire-byte, latency, and debug-task metrics are emitted by the candidate benchmark and checked against the output contract.
- CPU affinity and NUMA policy are declared evidence. The receipt separately records the applet's observed CPU affinity; the candidate wrapper remains responsible for pinning.
