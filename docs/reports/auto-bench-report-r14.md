# Auto Bench: pidx-perf-loop

## Verdict

`candidate-r14` wins with score 100.000, ahead of `baseline-v140` by 10.539%.

## Evidence identity

| Field | Value |
| --- | --- |
| Manifest SHA-256 | `d4134d501da6ae29420460eae2aa265216e9f9023d3b3822282497607281f27b` |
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
| `baseline-v140` | true | 90.465766 | 997.721789 | 0.984772 | 547.324219 | 3.552131 | 25.074219 | - | 1.486700 | 0.000000 |
| `candidate-r14` | true | 100.000000 | 1102.872204 | 0.978541 | 563.917969 | 3.210411 | 29.613281 | - | 1.477700 | 0.000000 |

## Findings

### pidx v0.14.0 baseline (0a1cc7e)

- Revision: `0a1cc7e2cc4aa5cee91aa64ecf898b283954fadc`
- Runtime: `gcc 12.2.0 -O3`
- Executable: `<workdir>/build/pidx-compare` (`1ce5fffc6d413454aa59533d4d2162eac7e7b6f8a3ad7a9e704fb819cabdde71`)
- Runtime artifacts: 0 digest-verified files
- Resource alerts: none
- Disqualifications: none

### pidx round 14 (POSI split: occurrences out of POST)

- Revision: `9d255023b0324d03c8bb9fa7ddcee2cebddadf23`
- Runtime: `gcc 12.2.0 -O3`
- Executable: `<workdir>/build/pidx-compare` (`056d981868d996b95bb7cc07cc2e93f1e1e55e3691876eefc9b69ab0ec066600`)
- Runtime artifacts: 0 digest-verified files
- Resource alerts: none
- Disqualifications: none

## Measurement limits

- `/proc` polling attributes the candidate process group. Processes that live for less than one sampling interval can be undercounted.
- Allocation, wire-byte, latency, and debug-task metrics are emitted by the candidate benchmark and checked against the output contract.
- CPU affinity and NUMA policy are declared evidence. The receipt separately records the applet's observed CPU affinity; the candidate wrapper remains responsible for pinning.
