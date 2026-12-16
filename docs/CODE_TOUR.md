# Code tour

This document is the shortest path through the source. It is organized by data flow rather than by directory listing.

## If you only have 10 minutes

Read these files in order:

1. `src/db.cpp` — write path, recovery entry, read candidate selection and DB-level API.
2. `src/version_set.cpp` — L0/L1+ state, candidate lookup and Manifest installation.
3. `src/table_cache.cpp` + `src/db_background.cpp` — bounded SSTable-reader ownership and streaming flush/compaction.
4. `src/sstable.cpp` — data block format, restart-array lookup, SSTable reader/builder.
5. `src/iterator.cpp` — bidirectional merged, versioned and snapshot iterators.

## Write path

```text
DB::Put / Delete
  -> writer queue / group commit
  -> WAL append
  -> mutable MemTable
  -> immutable MemTable
  -> background Flush
  -> SSTableBuilder
  -> VersionSet / Manifest install
```

Recommended files:

- `src/db.cpp`
- `src/wal.cpp` + `src/segmented_wal.cpp`
- `src/memtable.cpp`
- `src/sstable.cpp` (DataBlockBuilder + SSTableBuilder)
- `src/version_set.cpp`
- `src/manifest.cpp`

Crash-consistency order matters more than the class hierarchy. Follow the point at which bytes become durable and the point at which a new SSTable becomes authoritative in the Manifest.

## Point-read path

```text
snapshot sequence
  -> mutable MemTable
  -> immutable MemTable
  -> L0 overlap candidates
  -> L1+ range candidate lookup
  -> TableCache
  -> Bloom filter
  -> SSTable index / block lookup
  -> sharded BlockCache
  -> visible version resolution
```

Recommended files:

- `src/db.cpp`
- `src/version_set.cpp`
- `src/table_cache.cpp`
- `src/block_cache.cpp`
- `src/sstable.cpp` (SSTableReader)

Key scaling point: L0 files may overlap, while L1+ metadata is non-overlapping and can use range lookup instead of scanning all live tables.

## Compaction path

```text
VersionSet
  -> CompactionPicker
  -> selected overlapping inputs
  -> streaming merge
  -> incremental SSTableBuilder
  -> output split
  -> Manifest / Version install
  -> obsolete-file cleanup
```

Recommended files:

- `src/compaction_picker.cpp`
- `src/db_background.cpp` (CompactAllBackground streaming merge)
- `src/sstable.cpp` (SSTableBuilder)
- `src/version_set.cpp`

The current implementation does not implement subcompaction or a VersionEdit log; both are listed in the limitations.

## Range scans

Both scan directions share one merged, snapshot-isolated view over the active MemTable, the immutable MemTable and every overlapping SSTable. Both suppress tombstoned keys and collapse each user key to its newest version visible to the snapshot.

- `DB::Scan(begin, end, limit)` emits `[begin, end)` in ascending key order. `limit` keeps the first N rows.
- `DB::ScanReverse(begin, end, limit)` emits `[begin, end)` in descending key order. `limit` keeps the last N rows — the tail-pagination primitive that a forward scan cannot express without knowing the keys in advance.

An empty `end` means "no upper bound" and an empty `begin` means "no lower bound"; `begin >= end` (both non-empty) is `InvalidArgument`. `ScanReverse` output is the exact element-wise reverse of `Scan` on the same view, including values and sequences. Both directions have snapshot-taking overloads. Over TCP the commands are `SCAN <begin> <end>` and `SCAN_REVERSE <begin> <end>`.

Reverse iteration is built on a fully bidirectional iterator stack: every `InternalIterator` implements `SeekToLast`/`Prev`/`SeekForPrev` under the LevelDB contract, and the merging iterators carry twin forward/reverse heaps so changing direction never rebuilds from scratch. `minikv_iterator_reverse_test` pins the iterator contract; `minikv_db_scan_reverse_test` pins the DB-level mirror semantics, the high-end `limit`, tombstone/snapshot interaction and cross-layer merging.

## Correctness and evidence entry points

- [`ENGINEERING_WALKTHROUGH.md`](ENGINEERING_WALKTHROUGH.md) — problem-first design and debugging stories.
- [`BENCHMARK_RESULTS.md`](BENCHMARK_RESULTS.md) — completed local measurements.
- [`BENCHMARK_PLAN.md`](BENCHMARK_PLAN.md) — matched-baseline rules.
- [`LIMITATIONS.md`](LIMITATIONS.md) — scope, non-goals and known limitations.
- `scripts/run_minikv_crash_matrix.sh` — deterministic crash/reopen campaign.
- `scripts/run_minikv_rocksdb_baseline.sh` — same-contract RocksDB comparison.
- `apps/minikv_soak/main.cpp` — mixed-workload soak with an exact reference model.
