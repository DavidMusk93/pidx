# Auto Bench: pidx-perf-loop

## Verdict

`candidate-r7` wins with score 100.000, ahead of `baseline-v110` by 8.514%.

## Evidence identity

| Field | Value |
| --- | --- |
| Manifest SHA-256 | `9c95c3b9c0e0e3ec916c5e0a1948d3110f3f453691f532aeb3e227eb2cf931bd` |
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
| `baseline-v110` | true | 92.154257 | 442.040729 | 0.984846 | 547.277344 | 2.011475 | 25.074219 | - | 1.254000 | 0.000000 |
| `candidate-r7` | true | 100.000000 | 479.674781 | 0.983333 | 547.335938 | 1.884505 | 25.074219 | - | 1.348400 | 0.000000 |

## Findings

### pidx v0.11.0 baseline (181fd47)

- Revision: `181fd47ed98d5b443f63db2babf60f478a8b469e`
- Runtime: `gcc 12.2.0 -O3`
- Executable: `<workdir>/build/pidx-compare` (`2442748f52e21d66f6632459035db85bed74abeee53021c9f724519e6c3d4969`)
- Runtime artifacts: 0 digest-verified files
- Resource alerts: none
- Disqualifications: none

### pidx perf round 7 (lazy doc-length array)

- Revision: `a9b3e3c8f3a6ec299a64b024965dbd190d3d8c45`
- Runtime: `gcc 12.2.0 -O3`
- Executable: `<workdir>/build/pidx-compare` (`788a0e84ebca96d3e90acab7321a33ca47b46084b8d4f5d607cafd7752d3b735`)
- Runtime artifacts: 0 digest-verified files
- Resource alerts: none
- Disqualifications: none

## Measurement limits

- `/proc` polling attributes the candidate process group. Processes that live for less than one sampling interval can be undercounted.
- Allocation, wire-byte, latency, and debug-task metrics are emitted by the candidate benchmark and checked against the output contract.
- CPU affinity and NUMA policy are declared evidence. The receipt separately records the applet's observed CPU affinity; the candidate wrapper remains responsible for pinning.
