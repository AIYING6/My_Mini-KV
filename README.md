# MiniKV

MiniKV is a single-node C++20 LSM-tree storage engine built to study durability, read/write-path mechanics and failure recovery. It implements the classic write path (segmented WAL -> SkipList MemTable -> immutable MemTable -> SSTable -> Manifest/Version -> leveled compaction) with MVCC snapshots and bidirectional range scans on top.

## Highlights

| Area | What changed / measured locally |
| --- | --- |
| Point lookup | L0 overlap candidates + L1+ range lookup: at 500 SSTables **28,437 -> 1,062,333 reads/s** |
| Block cache | 16 sharded LRUs: about **0.98M -> 2.09M reads/s** under 5-thread contention |
| Compaction memory | streaming `SSTableBuilder`: peak RSS **63.9 -> 23.6 MB** |
| Optional Zstd blocks | deliberately compressible input: SSTable **41.87 MB -> 1.06 MB**; high-entropy input falls back to raw storage |
| 6-hour soak | **5,262,905,251 reads / 425,813,950 writes, 0 failures**, exact reference model **PASS** after Flush/Close/Reopen |
| Same-host RocksDB baseline | MiniKV/RocksDB throughput ratio at 100k ops, 8 threads: fillseq **0.818**, fillrandom **0.705**, readrandom **0.439**, overwrite **0.772**, scan **0.292** |

All numbers are from local runs on the hosts listed in [`docs/BENCHMARK_RESULTS.md`](docs/BENCHMARK_RESULTS.md); workloads and configuration are recorded there.

## Architecture

```text
Write path
  WriteBatch
    -> WAL / segmented WAL (CRC-protected)
    -> MemTable (Arena-backed SkipList)
    -> immutable MemTable
    -> background Flush
    -> SSTable + Bloom sidecar
    -> Manifest / Version
    -> leveled compaction

Read path
  snapshot sequence
    -> mutable MemTable
    -> immutable MemTable
    -> L0 overlapping candidates
    -> L1+ key-range lookup (at most one candidate per level)
    -> TableCache -> Bloom filter -> index/data block -> sharded BlockCache
    -> newest version visible to the requested snapshot
```

## Implemented capabilities

- CRC-protected WAL and segmented-WAL recovery; a truncated WAL tail is repaired while a CRC failure refuses to open;
- Arena-backed SkipList MemTable, one immutable MemTable, and background flush;
- SSTable data blocks with prefix compression and restart points; point lookups binary-search the restart array and decode only the matching interval;
- optional per-data-block Zstd compression (SSTable v3) with raw fallback when compression would enlarge a block; v1/v2 tables remain readable;
- Bloom sidecars, 16-shard LRU block cache, bounded LRU TableCache;
- Manifest/Version management with startup cleanup of unreferenced and stale temporary files;
- sequence-based snapshots and MVCC-visible reads;
- bidirectional range scans: `DB::Scan` ascending and `DB::ScanReverse` descending over the same snapshot-isolated merged view, including values and sequence numbers;
- writer queue, group commit and write-stall backpressure; separate flush and compaction workers with serialized Manifest installation;
- leveled compaction with overlap-aware picking, streaming output and user-key output splitting;
- deterministic fault injection, corruption/recovery tests, a six-point crash matrix and a simple TCP service wrapper (`minikv-server`).

## Scope and limits

MiniKV is single-node: no replication, Raft or sharding, and snapshots are not multi-key ACID transactions. The compaction scheduler is simpler than RocksDB (no subcompactions or dynamic level sizing), the block cache is sharded LRU rather than lock-free, Manifest persistence rewrites a full metadata snapshot, and file I/O uses `pread` rather than `io_uring` or `O_DIRECT`. The complete list is in [`docs/LIMITATIONS.md`](docs/LIMITATIONS.md).

## Build and test

Requirements: Linux, CMake >= 3.28, Ninja, a C++20 compiler, and Zstd development headers.

```bash
cmake -S . -B build -G Ninja \
  -DCMAKE_BUILD_TYPE=Debug \
  -DMINIKV_WARNINGS_AS_ERRORS=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

Shortcut (defaults to four build jobs):

```bash
bash scripts/quickstart.sh
```

Override with `BUILD_DIR`, `BUILD_TYPE`, or `BUILD_JOBS` when needed. For a pinned package-manager path, `vcpkg.json` declares the Zstd dependency and `scripts/bootstrap_vcpkg.sh` pins the vcpkg checkout:

```bash
bash scripts/bootstrap_vcpkg.sh
export VCPKG_ROOT="$PWD/.external/vcpkg"
cmake --preset vcpkg-debug
cmake --build --preset vcpkg-debug
ctest --preset vcpkg-debug
```

Sanitizer and fuzzer presets are defined in `CMakePresets.json` (`asan`, `tsan`) and wired into CI.

## Verification

- `ctest --test-dir build --output-on-failure` — 72 unit tests plus the TCP health/stats integration test and a workload-benchmark smoke test;
- `bash scripts/run_minikv_crash_matrix.sh build` — 6 crash points x 3 SIGKILL rounds, each database reopened and compared against a reference model;
- `bash scripts/run_minikv_tcp_demo.sh build` — TCP end-to-end `PUT`/`GET`/`DELETE`/`SCAN`/`SCAN_REVERSE`;
- `bash scripts/run_minikv_rocksdb_baseline.sh build benchmark-output/minikv-rocksdb` — matched-contract MiniKV/RocksDB comparison;
- `minikv-soak <scratch-dir> 21600 5000 4 0` (Release build) — 6-hour mixed-workload soak; the 2026-12-16 run is recorded in [`docs/evidence/minikv-6h-soak-20261216/EVIDENCE_REPORT.md`](docs/evidence/minikv-6h-soak-20261216/EVIDENCE_REPORT.md).

## More documentation

- [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) — write, read and compaction paths as diagrams.
- [`docs/DESIGN.md`](docs/DESIGN.md) — design decisions, trade-offs and rejected alternatives.
- [`docs/CODE_TOUR.md`](docs/CODE_TOUR.md) — shortest read path through the source.
- [`docs/ENGINEERING_WALKTHROUGH.md`](docs/ENGINEERING_WALKTHROUGH.md) — problem, change, evidence and trade-off notes.
- [`docs/BENCHMARK_PLAN.md`](docs/BENCHMARK_PLAN.md) — benchmark rules and workload matrix.
- [`docs/BENCHMARK_RESULTS.md`](docs/BENCHMARK_RESULTS.md) — recorded benchmark results and how to read them.
- [`docs/REPRODUCIBILITY.md`](docs/REPRODUCIBILITY.md) — commands to reproduce measurements.
- [`docs/LIMITATIONS.md`](docs/LIMITATIONS.md) — scope and known limitations.
- [`docs/NON_GOALS.md`](docs/NON_GOALS.md) — what is intentionally left out.
- [`docs/REFERENCES.md`](docs/REFERENCES.md) — reference projects, borrowed ideas and what was deliberately not borrowed.
