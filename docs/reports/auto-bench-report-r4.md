# Auto Bench: pidx-perf-loop

## Verdict

`candidate-r4` wins with score 100.000, ahead of `baseline-v090` by 7.497%.

## Evidence identity

| Field | Value |
| --- | --- |
| Manifest SHA-256 | `3f2ea54e9d37586c268524eae7bf8001ce25107c55cd631cff8ccc863ec0e187` |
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
| `baseline-v090` | true | 93.025512 | 418.109838 | 0.984081 | 544.597656 | 2.103379 | 25.074219 | - | 1.648900 | 0.000000 |
| `candidate-r4` | true | 100.000000 | 449.457175 | 0.984091 | 547.339844 | 1.945957 | 25.078125 | - | 1.539100 | 0.000000 |

## Findings

### pidx v0.9.0 baseline (9186e8c)

- Revision: `9186e8ce421fbfdbe770ef0e89005280095f3eea`
- Runtime: `gcc 12.2.0 -O3`
- Executable: `<workdir>/build/pidx-compare` (`37709c53d81f767d84a318b65e4571cfaafeb4f32614f6ab8aca76a607a91ef8`)
- Runtime artifacts: 0 digest-verified files
- Resource alerts: none
- Disqualifications: none

### pidx perf round 4 (search-loop direct access, TERM batching, tok table)

- Revision: `9113888e1f64ac9d99bc514c821d432de432895c`
- Runtime: `gcc 12.2.0 -O3`
- Executable: `<workdir>/build/pidx-compare` (`a18cb8109513716801ab59a5447a21bafc924116848084f1c7abf0dffaf7a98c`)
- Runtime artifacts: 0 digest-verified files
- Resource alerts: none
- Disqualifications: none

## Measurement limits

- `/proc` polling attributes the candidate process group. Processes that live for less than one sampling interval can be undercounted.
- Allocation, wire-byte, latency, and debug-task metrics are emitted by the candidate benchmark and checked against the output contract.
- CPU affinity and NUMA policy are declared evidence. The receipt separately records the applet's observed CPU affinity; the candidate wrapper remains responsible for pinning.
