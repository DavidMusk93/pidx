# Auto Bench: pidx-perf-loop

## Verdict

`baseline-v120` wins with score 100.000, ahead of `candidate-r8` by 2.880%.

## Evidence identity

| Field | Value |
| --- | --- |
| Manifest SHA-256 | `6de05fd86def22f62fbed07e5a5b606b7922936f56a00a4b4baccab466ad41c0` |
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
| `baseline-v120` | true | 100.000000 | 500.347327 | 0.989191 | 547.371094 | 1.844719 | 25.074219 | - | 1.208800 | 0.000000 |
| `candidate-r8` | true | 97.200860 | 486.341904 | 0.986843 | 547.339844 | 1.915081 | 25.074219 | - | 1.222600 | 0.000000 |

## Findings

### pidx v0.12.0 baseline (a9d3563)

- Revision: `a9d3563a3ab7c700d29acb4f7188fcc6af36233f`
- Runtime: `gcc 12.2.0 -O3`
- Executable: `<workdir>/build/pidx-compare` (`3d9d95579fd060ac1f7693ad4483fae735b79457d0f89d85e3b1b643d64fc31e`)
- Runtime artifacts: 0 digest-verified files
- Resource alerts: none
- Disqualifications: none

### pidx perf round 8 (atomic lazy fast paths, seek bypass)

- Revision: `accbb60aaf072f56ccefbc0fc7ffe37cde3bb3a9`
- Runtime: `gcc 12.2.0 -O3`
- Executable: `<workdir>/build/pidx-compare` (`37f0ef873e0b4149cea5a4ed9f551ec71b49eda804a9ec2f87e33154fda9ffab`)
- Runtime artifacts: 0 digest-verified files
- Resource alerts: none
- Disqualifications: none

## Measurement limits

- `/proc` polling attributes the candidate process group. Processes that live for less than one sampling interval can be undercounted.
- Allocation, wire-byte, latency, and debug-task metrics are emitted by the candidate benchmark and checked against the output contract.
- CPU affinity and NUMA policy are declared evidence. The receipt separately records the applet's observed CPU affinity; the candidate wrapper remains responsible for pinning.
