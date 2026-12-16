# Local benchmark results

These measurements are from development runs on the machines described below. Rerun them on your own machine for comparable numbers.

## Environment

The historical optimization sections (point lookup, streaming compaction, sharded BlockCache) were recorded on a Linux 6.18.35 x86_64 host with a 5-core Intel Xeon Platinum 8573C allocation and `g++ 14.2.0`. The compression A/B was recorded separately on a 5-vCPU AMD EPYC 9V74 container with `g++ 14.2.0` and Zstd 1.5.7. The 6-hour soak ran on a WSL2 Ubuntu 24.04 host. The RocksDB baseline ran on a WSL2 host (Intel i5-10200H, 8 vCPU) with `g++ 13.3.0` and RocksDB 8.9.1. Throughput values from different hosts must not be compared directly. All measurements use Release builds (`CMAKE_BUILD_TYPE=Release`).

## MiniKV point lookup

Workload: random reads after generating disjoint L1 SSTables, 8 keys per SSTable, 64-byte values, warmed block cache, 200,000 measured reads. Both binaries were release builds and ran the same benchmark source.

| L1 SSTables | Original reads/s | Current reads/s | Original avg | Current avg |
| ---: | ---: | ---: | ---: | ---: |
| 100 | 140,783 | 403,426 | 7.10 us | 2.48 us |
| 500 | 28,437 | 1,062,333 | 35.17 us | 0.94 us |

The original path copied the full reader map and scanned every table descriptor on each GET. The current path uses L0 overlap candidates and binary search in each non-overlapping L1+ level. The widening gap at 500 files is the important result: the old hot path scaled with SSTable count while the new candidate selection does not.

## MiniKV streaming compaction memory

Input: two L0 SSTables, each containing 10,000 keys with 4 KiB values; both versions compacted the exact same pre-generated database directory.

| Compaction implementation | Peak RSS | Compaction time |
| --- | ---: | ---: |
| original: materialize full output vector | 63.9 MB | 1.864 s |
| current: incremental `SSTableBuilder` | 23.6 MB | 1.643 s |

Peak RSS fell by about **63%** in this run. The new compaction path keeps only the versions for the current user key, Bloom keys and the SSTable index while streaming values into data blocks.

## MiniKV sharded BlockCache

An isolated concurrent cache benchmark first showed that the original global-LRU mutex was a real contention point: adding readers reduced aggregate cache-operation throughput instead of scaling it. The DB path was then changed to use 16 independent LRU shards.

A subsequent 5-thread RandomRead development run reported:

| Cache configuration | RandomRead throughput |
| --- | ---: |
| 1 shard | ~0.982M reads/s |
| 16 shards | ~2.089M reads/s |

That is about **2.13x** in the local run on this machine. The implementation is also covered by `minikv_block_cache_sharded_test`, which exercises concurrent hits, aggregate statistics and file invalidation across shards.

## MiniKV optional Zstd block compression

This is a **local mechanism A/B**, not a RocksDB comparison. It uses the same Release binary, deterministic seed, and workload for both arms. Command: `scripts/run_minikv_compression_benchmark.sh <release>/bin/minikv-workload-benchmark`.

In this A/B, `group_commit_delay_us` is forced to **0**, and the benchmark reports request-path Put time separately from the explicit final Flush. Zstd compression happens while SSTable blocks are materialized during Flush, so Put throughput alone is **not** used as a proxy for compression CPU cost. `flush_seconds` measures wall-clock SSTable materialization (compression + serialization + file I/O), while `end_to_end_ops_s` combines Put time and the final Flush. It is therefore a net wall-clock materialization measurement, not a CPU-only profile.

Recorded host: 5-vCPU AMD EPYC 9V74 container, `g++ 14.2.0`, Zstd 1.5.7. Workload: 10,000 `fillrandom` operations/keys, 4 KiB values, one client thread, `sync=0`, Zstd level 3, group-commit delay 0, three repetitions per arm. Values below are medians; SSTable size was deterministic across repetitions.

| Value pattern | Compression | SSTable bytes | Put throughput | Flush wall time | End-to-end throughput |
| --- | --- | ---: | ---: | ---: | ---: |
| repeated bytes | none | 41,870,072 | 20,687.63 ops/s | 0.825956 s | 7,637.45 ops/s |
| repeated bytes | zstd | 1,060,297 | 20,210.32 ops/s | 0.541541 s | 9,610.79 ops/s |
| pseudo-random bytes | none | 41,870,072 | 19,719.74 ops/s | 0.829556 s | 7,487.84 ops/s |
| pseudo-random bytes | zstd | 41,870,072 | 19,265.65 ops/s | 0.979818 s | 6,713.29 ops/s |

For deliberately compressible input, Zstd reduced SSTable bytes by **97.47%**. Despite doing compression work, the much smaller write volume reduced Flush wall time by about **34.43%** and improved Put+Flush end-to-end throughput by about **25.84%** on this host. For deterministic high-entropy input, every block fell back to raw storage, so SSTable size was unchanged; attempting compression increased Flush wall time by about **18.11%** and reduced end-to-end throughput by about **10.34%**.

The request-path Put-throughput differences (about -2.31% and -2.30%) are not interpreted as compression cost because final SSTable compression is outside that timed region. The meaningful mechanism result is the Flush/end-to-end trade-off: compressible data can save enough I/O to outweigh compression work, while incompressible data pays the compression attempt before the raw fallback. CPU-cycle cost is not measured here; that would need profiler evidence.

`minikv_db_compression_recovery_test` separately covers compressed flush -> compaction -> Close/Reopen and reads the resulting v3 SSTables after reopening with a different future-output compression policy.

## MiniKV 6-hour mixed-workload soak (2026-12-16)

Single run of `minikv-soak` (Release build, `minikv-soak <dir> 21600 5000 4 0`) on the local WSL2 Ubuntu 24.04 host: 5,000-key keyspace, 4 reader threads + 1 writer thread, sync disabled, 21,600 s target duration.

| Metric | Result |
| --- | ---: |
| Program elapsed | 21,600.2 s (6 h active time) |
| Reads | 5,262,905,251 (~243.7k/s) |
| Writes | 425,813,950 (~19.7k/s) |
| Failures | 0 |
| Reference model after Flush -> Close -> Reopen | PASS (all 5,000 keys match the writer's last acknowledged value) |
| Background flushes / compactions | 236,069 / 64,147 |
| Write stalls | 46,565 (~0.011% of writes; intended single-immutable backpressure) |
| Sampled RSS (720 samples, 30 s wall interval) | ~4.2 MB at start, 46-48 MB plateau, peak 48.6 MB |
| Sampled open FDs | <= 14 |
| Free disk during run | 225 GB constant |

Wall-clock span was 30,954 s (~8 h 36 min) because the host suspended during the night; `steady_clock` excludes suspend time, so the workload itself ran for 21,600.2 s. Raw artifacts and a curated summary are in [`evidence/minikv-6h-soak-20261216/`](evidence/minikv-6h-soak-20261216/). This is one 6-hour result on a shared host.

## MiniKV vs RocksDB

Matched-contract comparison recorded on 2026-09-15 on a WSL2 host (8 vCPU Intel i5-10200H, 7.7 GiB RAM, `g++ 13.3.0`, RocksDB 8.9.1).

Contract: operations=100000, keys=100000, value_bytes=128, threads=8, sync=0.

| workload | MiniKV ops/s | RocksDB ops/s | MiniKV / RocksDB |
| --- | ---: | ---: | ---: |
| fillseq | 6,690.74 | 8,176.80 | 0.818 |
| fillrandom | 7,778.29 | 11,027.13 | 0.705 |
| readrandom | 173,261.54 | 394,292.70 | 0.439 |
| overwrite | 7,037.17 | 9,113.97 | 0.772 |
| scan | 64,719.30 | 221,744.88 | 0.292 |

This is a matched same-host baseline. Both sides are flushed before reporting `sstable_bytes` and `database_bytes`; the runner also reports physical-bytes/live-bytes ratios alongside throughput. Reproduce with `scripts/run_minikv_rocksdb_baseline.sh`.

## Short smoke (5 s)

A 5-second validation smoke of `minikv-soak` (5,000-key working set, 4 read threads + 1 write thread, sync disabled): 406,010 reads, 13,109 writes, 0 failures, 9 background flushes, 2 background compactions, 0 write stalls, exact reference model PASS after reopen. This is a harness smoke test only. The deterministic crash-matrix smoke passed **6/6** crash points on the same revision.

## Interpretation rules

- These numbers show specific bottlenecks under controlled workloads; they are local before/after comparisons, not a ranking against other systems.
- Numbers used elsewhere should be regenerated on a stable machine, repeated, and reported with the exact workload and configuration.
- Any throughput or latency figure quoted as a single result must be treated as one sample; repeat runs and report the spread before citing it.
- Multi-run spread matters most for tail latency and for noisy shared hosts: a single outlier should not be promoted to an architecture claim.
