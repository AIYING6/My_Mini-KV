# Benchmark plan

Report a performance number only with a matched baseline and reproducible configuration.

## Workloads

- FillSeq, FillRandom
- ReadRandom, ReadHot
- Overwrite, Delete
- Scan
- ReadWhileWriting
- recovery/crash-reopen

Matrix:

- keys: 100K, 1M, 5M
- value sizes: 16 B, 128 B, 1 KiB, 4 KiB
- threads: 1, 4, 8, 16, 32

Record: ops/s, p50/p95/p99, write amplification, read candidates/read amplification, cache hit ratio, L0 file count, write-stall time and RSS.

Block-cache contention has been profiled and the 1-shard vs 16-shard RandomRead comparison is recorded in [`BENCHMARK_RESULTS.md`](BENCHMARK_RESULTS.md).

## Normalized workload runner

`minikv-workload-benchmark <db-dir> <fillseq|fillrandom|readrandom|overwrite|scan> [operations] [keys] [value_bytes] [threads] [sync] [--compression=none|zstd] [--zstd-level=N] [--group-commit-delay-us=N] [--value-pattern=repeat|pseudo-random]`

The RocksDB adapter (`benchmarks/rocksdb_workload_benchmark.cpp`) implements the same CLI contract. Run `scripts/run_minikv_rocksdb_baseline.sh` only under matched operations/key-count/value-size/thread/sync settings. After the timed request phase, both adapters flush before reporting `sstable_bytes` and `database_bytes`; the runner also reports physical-bytes/live-bytes ratios alongside throughput. Treat those ratios as point-in-time physical-space measurements, not write amplification. If RocksDB development files are missing, the script reports `ROCKSDB_BASELINE_PENDING` instead of substituting unmatched numbers.

## Compression A/B

Use `scripts/run_minikv_compression_benchmark.sh` with the same binary and deterministic seed for both arms. The script forces `group_commit_delay_us=0` by default for this A/B and repeats each arm three times. Record `sstable_bytes`, request-path `throughput_ops_s`, `flush_seconds`, and `end_to_end_ops_s` for compression `none` versus `zstd`. Compression happens during SSTable materialization, so evaluate its wall-clock trade-off from Flush/end-to-end time rather than treating Put throughput as compression CPU cost. Run both the intentionally compressible `repeat` pattern and the high-entropy `pseudo-random` pattern; the latter verifies that the per-block raw fallback avoids systematic space regressions. These local mechanism measurements should not be read as a RocksDB comparison or a CPU-cycle measurement.

## Reliability campaign

`apps/minikv_soak/main.cpp` keeps one DB process alive under concurrent reads and writes, forces flush/compaction pressure, closes and reopens the DB, and compares the tracked keyspace against an exact reference model. Use 60 s for a smoke check and multi-hour durations (6 h / 24 h) for reliability claims; a short run does not cover long-run stability. Sample process RSS and open file descriptors alongside read/write/failure counters.
