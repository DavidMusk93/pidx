# Auto Bench: pidx-perf-loop-real

## Verdict

`baseline-v160` wins with score 100.000, ahead of `candidate-r16` by 48.326%.

## Evidence identity

| Field | Value |
| --- | --- |
| Manifest SHA-256 | `6930394b31c1519db091e7833d9f4238c92b6d2226c9e99102ad31bc4a14cbf0` |
| Scoring model | `resource-value-v1` |
| Measurement | `linux-procfs-process-group-sampled-wait4-io-v1` |
| Host | `benchmark-host` |
| Kernel | `6.1.0-54-amd64` |
| CPU affinity (observed) | `0-3` |
| Workload | 24000 searches operations; concurrency 1; connections 0; TLS false |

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
| `baseline-v160` | true | 100.000000 | 23154.616321 | 0.926282 | 60.078125 | 0.044202 | 7.863281 | - | 0.055800 | 0.000000 |
| `candidate-r16` | true | 67.419075 | 15610.628059 | 0.935778 | 56.402344 | 0.061777 | 5.242188 | - | 0.060900 | 0.000000 |

## Findings

### pidx v0.16.0 baseline (2a5d0ec)

- Revision: `2a5d0ecec42d77402d99f9927992748fff592534`
- Runtime: `gcc 12.2.0 -O3`
- Executable: `<workdir>/build/pidx-compare` (`2a144795053390fe5be3a04a32e398e553925295d4ca428ba81d4d9c63fa67a0`)
- Runtime artifacts: 0 digest-verified files
- Resource alerts: none
- Disqualifications: none

### pidx round 16 (inline df<=16)

- Revision: `bef13ac12ebed1d449d149c6e0691c674999a369`
- Runtime: `gcc 12.2.0 -O3`
- Executable: `<workdir>/build/pidx-compare` (`439127671b3b77acb61b5273c0f96d490853d53abdc531057293c429878fc781`)
- Runtime artifacts: 0 digest-verified files
- Resource alerts: none
- Disqualifications: none

## Measurement limits

- `/proc` polling attributes the candidate process group. Processes that live for less than one sampling interval can be undercounted.
- Allocation, wire-byte, latency, and debug-task metrics are emitted by the candidate benchmark and checked against the output contract.
- CPU affinity and NUMA policy are declared evidence. The receipt separately records the applet's observed CPU affinity; the candidate wrapper remains responsible for pinning.
