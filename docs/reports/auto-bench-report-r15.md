# Auto Bench: pidx-perf-loop

## Verdict

`baseline-v160` wins with score 100.000, ahead of `candidate-r15` by 2.874%.

## Evidence identity

| Field | Value |
| --- | --- |
| Manifest SHA-256 | `251f77b574f9fa1f39bf5636a1c9d1f46a5512043c55ca1695d49473ba73cfa2` |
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
| `baseline-v160` | true | 100.000000 | 1115.154426 | 0.981760 | 564.156250 | 3.237059 | 29.613281 | - | 1.487900 | 0.000000 |
| `candidate-r15` | true | 97.206147 | 1083.998655 | 0.980411 | 563.972656 | 3.333979 | 29.613281 | - | 1.627100 | 0.000000 |

## Findings

### pidx v0.16.0 baseline (2a5d0ec)

- Revision: `2a5d0ecec42d77402d99f9927992748fff592534`
- Runtime: `gcc 12.2.0 -O3`
- Executable: `<workdir>/build/pidx-compare` (`2a144795053390fe5be3a04a32e398e553925295d4ca428ba81d4d9c63fa67a0`)
- Runtime artifacts: 0 digest-verified files
- Resource alerts: none
- Disqualifications: none

### pidx round 15 (inline postings df<=4)

- Revision: `2a5d0ecec42d77402d99f9927992748fff592534`
- Runtime: `gcc 12.2.0 -O3`
- Executable: `<workdir>/build/pidx-compare` (`c72b2bea1b1a0f8a95f1c02867a0944139f9a995514ed12f7aff7925de6da425`)
- Runtime artifacts: 0 digest-verified files
- Resource alerts: none
- Disqualifications: none

## Measurement limits

- `/proc` polling attributes the candidate process group. Processes that live for less than one sampling interval can be undercounted.
- Allocation, wire-byte, latency, and debug-task metrics are emitted by the candidate benchmark and checked against the output contract.
- CPU affinity and NUMA policy are declared evidence. The receipt separately records the applet's observed CPU affinity; the candidate wrapper remains responsible for pinning.
