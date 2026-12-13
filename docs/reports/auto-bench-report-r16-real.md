# Auto Bench: pidx-perf-loop-real

## Verdict

No decision is justified by this run.

- top score margin 0.067% is below required 2.000%

## Evidence identity

| Field | Value |
| --- | --- |
| Manifest SHA-256 | `92e472fd1d6681b31bb33c56021b0ed92afd84fe6db70beec698ebaca180ada6` |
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
| `baseline-v160` | true | 99.933223 | 23621.062390 | 0.944744 | 60.085938 | 0.042672 | 7.863281 | - | 0.059700 | 0.000000 |
| `candidate-r16` | true | 100.000000 | 23636.846446 | 0.935082 | 56.335938 | 0.039784 | 5.242188 | - | 0.059300 | 0.000000 |

## Findings

### pidx v0.16.0 baseline (2a5d0ec)

- Revision: `2a5d0ecec42d77402d99f9927992748fff592534`
- Runtime: `gcc 12.2.0 -O3`
- Executable: `<workdir>/build/pidx-compare` (`2a144795053390fe5be3a04a32e398e553925295d4ca428ba81d4d9c63fa67a0`)
- Runtime artifacts: 0 digest-verified files
- Resource alerts: none
- Disqualifications: none

### pidx round 16 (inline df<=16)

- Revision: `493e6546fa5c296a7d5c00d45d893e13ea08d745`
- Runtime: `gcc 12.2.0 -O3`
- Executable: `<workdir>/build/pidx-compare` (`d6ebdfa7cb7c24ca8b892b9da5e25f141ed43ef46feb9ee8bf8d0a03e7483a7c`)
- Runtime artifacts: 0 digest-verified files
- Resource alerts: none
- Disqualifications: none

## Measurement limits

- `/proc` polling attributes the candidate process group. Processes that live for less than one sampling interval can be undercounted.
- Allocation, wire-byte, latency, and debug-task metrics are emitted by the candidate benchmark and checked against the output contract.
- CPU affinity and NUMA policy are declared evidence. The receipt separately records the applet's observed CPU affinity; the candidate wrapper remains responsible for pinning.
