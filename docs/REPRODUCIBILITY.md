# Reproducibility guide

This document separates **implemented benchmark harnesses** from **results actually measured on the validation environment**.

## 1. Clean build and regression

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DMINIKV_WARNINGS_AS_ERRORS=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

## 2. Normalized workloads

The workload binary supports:

- `fillseq`
- `fillrandom`
- `readrandom`
- `overwrite`
- `scan` (16 rows per operation)

Example:

```bash
build/bin/minikv-workload-benchmark /tmp/minikv-bench readrandom 100000 100000 128 8 0
```

Arguments after the workload are `operations keys value_bytes threads sync`; optional flags include compression, Zstd level, value pattern, and Group Commit delay.

### Compression A/B

```bash
scripts/run_minikv_compression_benchmark.sh build/bin/minikv-workload-benchmark
```

Defaults: `MINIKV_COMPRESSION_OPERATIONS=10000`, `MINIKV_COMPRESSION_KEYS=10000`, `MINIKV_COMPRESSION_VALUE_BYTES=4096`, `MINIKV_COMPRESSION_THREADS=1`, `MINIKV_COMPRESSION_GROUP_COMMIT_DELAY_US=0`, `MINIKV_COMPRESSION_REPEATS=3`. Put timing is reported separately from `flush_seconds` and combined `end_to_end_ops_s`; use the Flush/end-to-end metrics for compression wall-clock trade-offs because compression occurs while materializing SSTables.

## 3. MiniKV vs RocksDB

The repository contains a RocksDB adapter implementing the same benchmark contract. If RocksDB is installed through `pkg-config`, the runner detects it automatically. Otherwise provide compile/link flags explicitly.

```bash
KV_BENCH_OPS=100000 \
KV_BENCH_KEYS=100000 \
KV_BENCH_VALUE_BYTES=128 \
KV_BENCH_THREADS=8 \
KV_BENCH_SYNC=0 \
scripts/run_minikv_rocksdb_baseline.sh build benchmark-output/minikv-rocksdb
```

Manual library location example:

```bash
ROCKSDB_CXXFLAGS='-I/opt/rocksdb/include' \
ROCKSDB_LDFLAGS='-L/opt/rocksdb/lib -lrocksdb -pthread' \
scripts/run_minikv_rocksdb_baseline.sh build benchmark-output/minikv-rocksdb
```

If RocksDB development files are absent the script prints `ROCKSDB_BASELINE_PENDING` instead of fabricating a comparison. When available, each engine is explicitly flushed before size accounting; the summary records throughput, `sstable_bytes`, `database_bytes`, and post-flush physical-bytes/live-bytes ratios. These size ratios are point-in-time physical-space measurements, not write-amplification measurements.

## 4. Crash matrix

```bash
CRASH_ROUNDS=3 bash scripts/run_minikv_crash_matrix.sh build
```

Runs the six crash points (`after_wal_sync`, `after_sstable_build`, `before_manifest_save`, `after_manifest_save`, `before_wal_reclaim`, `before_compaction_manifest`), kills the process at each point and reopens every database against the recorded progress frontier.

## 5. Mixed-workload soak

```bash
build/bin/minikv-soak /tmp/minikv-soak 60 5000 4 0
```

Arguments: `<scratch-dir> <seconds> <keyspace> <readers> <sync>`. The process runs concurrent readers and one writer, forces flush/compaction pressure, closes and reopens the DB and compares every tracked key against an exact reference model. Use 60 s for a smoke check and 21600 s (6 h) or 86400 s (24 h) for longer campaigns; print `MINIKV_SOAK_OK` with the counters on success. The recorded 6-hour run used `21600 5000 4 0` ([`evidence/minikv-6h-soak-20261216/`](evidence/minikv-6h-soak-20261216/)).

## 6. Sanitizers and fuzzers

```bash
cmake -S . -B build-asan -G Ninja -DCMAKE_BUILD_TYPE=Debug \
  -DMINIKV_ENABLE_ASAN=ON -DMINIKV_ENABLE_UBSAN=ON -DMINIKV_WARNINGS_AS_ERRORS=ON
cmake --build build-asan --parallel
ctest --test-dir build-asan --output-on-failure

cmake -S . -B build-tsan -G Ninja -DCMAKE_BUILD_TYPE=Debug \
  -DMINIKV_ENABLE_TSAN=ON -DMINIKV_WARNINGS_AS_ERRORS=ON
cmake --build build-tsan --parallel
ctest --test-dir build-tsan --output-on-failure

cmake -S . -B build-fuzz -G Ninja -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_CXX_COMPILER=clang++ -DMINIKV_BUILD_TESTS=OFF \
  -DMINIKV_BUILD_EXAMPLES=OFF -DMINIKV_BUILD_FUZZERS=ON
cmake --build build-fuzz --parallel \
  --target minikv_tcp_protocol_fuzz minikv_wal_fuzz minikv_sstable_fuzz
```

## 7. Shell-script executable bits on Windows

Every `scripts/*.sh` is committed with mode `100755`; CI and the demo scripts
execute them directly. A Windows checkout or a ZIP round-trip can drop the bit.
`scripts/prepare_git_filemodes.py` rewrites the index so that every tracked
shell script is `100755` again, without touching the working tree:

```bash
python scripts/prepare_git_filemodes.py
git ls-files --stage -- scripts/*.sh   # every entry should start with 100755
```

## 8. Local verification results

Recorded on the validation environment:

- GCC clean Release `-Werror` build: **PASS**; CTest: **74/74 PASS** (72 unit tests plus the TCP health/stats integration test and the workload-benchmark smoke test);
- deterministic crash matrix: **6/6 PASS** (one round per crash point);
- 6-hour soak: **PASS**, 0 failures and exact-reference-model recovery PASS after reopen (see [`BENCHMARK_RESULTS.md`](BENCHMARK_RESULTS.md)).

The 5-second smoke and short crash-matrix checks are qualification runs, not long-run stability evidence.
