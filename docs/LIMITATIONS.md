# Limitations and scope

## MiniKV

- Single-node storage engine; no consensus, replication or sharding.
- Snapshot reads are not full database transactions.
- Compaction output is streamed and split by target file size, and L1+ picking considers target-level overlap; scheduling is simpler than RocksDB (no subcompactions, dynamic level sizing or production-grade write-amplification tuning).
- SSTables support optional per-data-block Zstd compression with a raw fallback when the compressed representation is not smaller. The current implementation does not use dictionaries, adaptive per-level compression policies, or background recompression; those CPU/space trade-offs are kept simple.
- The block cache is sharded (default 16 shards in `DBOptions`), but it is still an LRU design with per-shard mutexes rather than a lock-free cache.
- Open SSTable readers are bounded by an LRU TableCache (default 256 entries); concurrent operations can temporarily retain additional reader references while their reads are active.
- Startup removes Manifest-unreferenced SST/bloom files and stale SST/bloom temp files.
- The write path still keeps at most one immutable MemTable, so sustained flush lag can intentionally backpressure writers.
- Manifest persistence remains a full metadata snapshot rewrite rather than an append-only VersionEdit log.
- No production direct-I/O/io_uring/SPDK path.
- A same-contract RocksDB benchmark adapter and runner are included. A same-host MiniKV/RocksDB baseline from the 2026-09-15 run is recorded in [`BENCHMARK_RESULTS.md`](BENCHMARK_RESULTS.md) (MiniKV/RocksDB: fillseq 0.818, fillrandom 0.705, readrandom 0.439, overwrite 0.772, scan 0.292 at 100k ops / 8 threads). It is a same-host comparison; shared-runner CI numbers are not used as performance data.
- Point lookups binary-search the in-block restart array before decoding a single restart interval, but the block index and filter are still separate sidecar/index structures rather than inlined into the SST format.

## Reliability evidence

- The repository includes an exact-reference-model mixed-workload soak (4 readers + 1 writer, 5,000 keys, sync off), a deterministic crash matrix and fault-injection tests. One 6-hour soak completed on 2026-12-16 (5,262,905,251 reads / 425,813,950 writes, 0 failures, exact reference model PASS after Flush/Close/Reopen; see [`evidence/minikv-6h-soak-20261216/EVIDENCE_REPORT.md`](evidence/minikv-6h-soak-20261216/EVIDENCE_REPORT.md)). That was a single run on a shared WSL2 host.
