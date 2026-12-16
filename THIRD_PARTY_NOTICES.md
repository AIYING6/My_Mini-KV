# Third-party dependencies and design lineage

This file records runtime/build dependencies and design lineage. It is not a
replacement for the license files shipped by the corresponding third parties.

## Zstandard (Zstd)

MiniKV uses the Zstandard library for optional SSTable data-block compression. The
implementation links against a system/vcpkg-provided `libzstd`; Zstd is not vendored
in this repository.

## pthread / Linux system interfaces

MiniKV uses the C++20 standard library, POSIX threads through CMake
`Threads::Threads`, and Linux/POSIX file interfaces including `pread`, `fsync` and
directory sync.

## Optional RocksDB comparison adapter

`benchmarks/rocksdb_workload_benchmark.cpp` and `scripts/run_minikv_rocksdb_baseline.sh`
are optional and are built only when RocksDB development files are available. RocksDB
is not vendored into this repository and keeps its own license.

## Design references

MiniKV's on-disk layout and iterator contract follow ideas documented in LevelDB and
RocksDB (restart-point blocks, Manifest/Version metadata, the bidirectional iterator
contract). [`docs/REFERENCES.md`](docs/REFERENCES.md) records what was borrowed and
what was deliberately not borrowed. These are independent implementations, not
copies of upstream source.
