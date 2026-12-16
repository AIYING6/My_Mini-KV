# Engineering walkthrough

This is a problem-first walkthrough of the MiniKV work. It records the symptom, the change, the measured evidence and the remaining trade-off.

## 1. LSM point-read scaling

### Symptom

The original read path copied reader metadata and scanned all table descriptors on every GET. Cost grew with SSTable count.

### Change

The current VersionSet returns all overlapping L0 candidates but uses range-based lookup for non-overlapping L1+ files. Table readers are obtained through a bounded LRU TableCache rather than permanently holding one file descriptor per live SSTable.

### Evidence

At 500 generated SSTables, the recorded workload improved from 28,437 to 1,062,333 reads/s. That is a local mechanism A/B; the RocksDB comparison is a separate experiment.

## 2. Compaction memory amplification

### Symptom

Materializing the full compaction output in memory made peak RSS scale with output size.

### Change

Compaction now streams merged entries into `SSTableBuilder` and splits outputs incrementally.

### Evidence

Peak RSS dropped from 63.9 MB to 23.6 MB in the recorded local workload while compaction time also decreased slightly.

### Trade-off

The implementation still uses one compaction worker and does not implement subcompaction.

## 3. Crash consistency and file reconciliation

### Invariant

Recovery must derive authoritative live state from durable metadata, not from whichever files happen to exist after a crash.

### Mechanism

MiniKV uses CRC-protected WAL recovery and an authoritative Manifest/Version state. Startup reconciliation removes stale temporary files and unreferenced SSTable/Bloom artifacts left by crashes after metadata installation but before obsolete-file deletion.

### Evidence

The repository includes deterministic fault injection, corruption/reopen tests and a six-point crash matrix.

## 4. Scope and caveats

- On the same-host RocksDB benchmark, MiniKV ran at 0.29-0.82x RocksDB throughput; the numbers are recorded as-is in [`BENCHMARK_RESULTS.md`](BENCHMARK_RESULTS.md).
- MiniKV is single-node and does not implement replication or sharding.
- Snapshots isolate reads; they are not multi-key ACID transactions.

What the results show is narrower: specific bottlenecks were reproduced, mechanisms were changed, and the same local workload was rerun with the correctness checks in place.
