# Auto Bench: pidx-perf-loop-real

## Verdict

`baseline-v180` wins with score 100.000, ahead of `candidate-r18` by 6.075%.

## Evidence identity

| Field | Value |
| --- | --- |
| Manifest SHA-256 | `1a4792e81811becf455703d6035b5cce282a20cd3bc46ceb50d40785ddd36738` |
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
| `baseline-v180` | true | 100.000000 | 22400.885023 | 0.933370 | 56.300781 | 0.042519 | 5.242188 | - | 0.064500 | 0.000000 |
| `candidate-r18` | true | 94.272542 | 21117.883821 | 0.941506 | 56.339844 | 0.044817 | 5.089844 | - | 0.077700 | 0.000000 |

## Findings

### pidx v0.18.0 baseline (c0a7b3d)

- Revision: `c0a7b3daf5a48c21baffdff5b180f6e3951b5c4c`
- Runtime: `gcc 12.2.0 -O3`
- Executable: `<workdir>/build/pidx-compare` (`5077bf42849953c0b3d665fb11819690f8385298831d8040efe05df9d2b37291`)
- Runtime artifacts: 0 digest-verified files
- Resource alerts: none
- Disqualifications: none

### pidx round 18 (fixed-width compact TERM)

- Revision: `4c1593baebd367317c9701e7088e40042d640150`
- Runtime: `gcc 12.2.0 -O3`
- Executable: `<workdir>/build/pidx-compare` (`6347379761438a6bd07d7ca9866091ec8f8332d0f4275c483c6832d4fce95bb4`)
- Runtime artifacts: 0 digest-verified files
- Resource alerts: none
- Disqualifications: none

## Measurement limits

- `/proc` polling attributes the candidate process group. Processes that live for less than one sampling interval can be undercounted.
- Allocation, wire-byte, latency, and debug-task metrics are emitted by the candidate benchmark and checked against the output contract.
- CPU affinity and NUMA policy are declared evidence. The receipt separately records the applet's observed CPU affinity; the candidate wrapper remains responsible for pinning.
