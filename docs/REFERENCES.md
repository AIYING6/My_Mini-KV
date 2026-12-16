# Reference projects and borrowed ideas

This file records the external projects this repository was compared against, what was borrowed, and — equally important — what was deliberately **not** borrowed. Each entry names the mechanism, its source and whether it was used.

## Reference projects

| Project | What it is | Why it was studied |
| --- | --- | --- |
| [skyzh/mini-lsm](https://github.com/skyzh/mini-lsm) (~4.2k stars, active) | Rust LSM course: starter, reference solution, mdBook, compaction simulator | Closest positioning: a teaching-grade LSM with a course-grade narrative structure |
| [google/leveldb](https://github.com/google/leveldb) | Production LSM library, architectural origin of the genre | Directory layering (`util/table/db/include`), Env abstraction, reference-model testing, bidirectional iterator contract |
| [facebook/rocksdb](https://github.com/facebook/rocksdb) | Industry-standard embedded engine | Pluggable infrastructure (Env/FileSystem/Cache/Compression as interfaces), `db_stress` harness |
| [Vanilla-Beauty/tiny-lsm](https://github.com/Vanilla-Beauty/tiny-lsm) (~334 stars) | C++ educational LSM with Redis RESP | Same language and lane; WiscKey value separation and an SST visualization tool |

## Borrowed and implemented

### Bidirectional iteration (from LevelDB's `Iterator` contract)

LevelDB's iterator interface treats `Prev`/`SeekToLast`/`SeekForPrev` as first-class. MiniKV's `InternalIterator` previously only moved forward. Every iterator in the engine is now fully bidirectional, including the heap-based merging iterators that were originally left forward-only:

- `VectorIterator` fully implements reverse iteration, including the before-first sentinel so `Next()` after a reverse walk to the start revives on the first element.
- `SSTableIterator` fully implements reverse iteration, including backward block loads.
- `MergingIterator` and `VersionedMergingIterator` carry **two heaps** — a forward heap `(key ASC, sequence DESC)` and a reverse heap `(key DESC, sequence ASC)`, the exact mirror — selected by a direction flag. This avoids rebuilding the heap on every step. Direction switches (`Next` after `Prev`, or vice versa) re-anchor on the current key via `Seek`/`SeekForPrev` and skip the anchor's versions so the first output is strictly adjacent.
- `SnapshotFilterIterator` scans a key's **whole** version run in reverse: because reverse iteration presents versions oldest-first, "first visible" would select the wrong version, so it keeps the greatest sequence ≤ snapshot.
- `SeekForPrev(target)` is a public virtual on `InternalIterator` with a default composed from `Seek` + `Prev`/`SeekToLast`; every bidirectional cursor gets it for free, and merging iterators override it to re-seat every child in one pass.

The DB-level `Scan` API remains forward-only. The reverse surface is exposed as `DB::ScanReverse`, which emits `[begin, end)` in descending order and is the primitive that makes tail pagination possible (`limit` counts from the high end). The TCP protocol exposes it as `SCAN_REVERSE <begin> <end>`.

### Restart-array binary search for point lookups (from LevelDB's `Block::Seek`)

LevelDB never decodes a whole data block to find one key: it binary-searches the restart array, then linearly scans the single restart interval. MiniKV already wrote restart points (every `sstable_restart_interval` entries, full key, shared prefix 0) but `SSTableReader::Get` ignored them and decoded the entire block.

`SSTableReader::Get` now goes through `LoadBlockPayload` + `GetInBlock`: the raw (decompressed) payload is fetched via the block cache, the restart array is binary-searched for the last restart key ≤ target, and only that interval is decoded. Any structural surprise (missing restart array, non-zero first restart, decode failure inside the probe) falls back to the fully validated `DecodeDataBlock` path, so result and error semantics are identical to the slow path. On-disk format is unchanged.

## Studied and deliberately not borrowed

| Idea | Source | Why not (for this repository) |
| --- | --- | --- |
| Env / FileSystem virtual interface | LevelDB/RocksDB | Real value, but a cross-cutting refactor of every file call site. The current fault-injection points plus `MINIKV_CRASH_POINT` cover the crash-consistency scenarios the tests actually exercise. Revisit if a second storage backend becomes a goal. |
| Filter block inside the SST file | LevelDB | MiniKV uses `.bloom` sidecar files. The sidecar costs one extra open per reader and more orphan-cleanup logic, but it keeps the SST format independent of the filter policy and keeps v1/v2/v3 tables readable. Migrating the on-disk format is not justified by a demonstrated problem. |
| WiscKey value separation (vlog) | tiny-lsm / Wisckey paper | Addresses write amplification for large values. MiniKV's measured workloads (64 B – 4 KiB values) do not exhibit that bottleneck; adding a vlog adds a second durability surface without evidence it pays off here. |
| Compaction simulator | mini-lsm | Good teaching tool; recorded here as a candidate P2 item rather than implemented now, because the deterministic compaction tests already pin picker behavior. |
| Multi-compaction-strategy plugins (tiered/simple-leveled) | mini-lsm | `DESIGN.md` section 1 explains why leveled was chosen: the read-path and overlap invariants are the project's measurement focus. Strategy plurality would dilute that. |

## What MiniKV does that these references do not emphasize

Kept as differentiators, not accidentally:

- deterministic crash-point matrix with reopen validation (6 points x N rounds, SIGKILL-based);
- recovery semantics that distinguish a truncated WAL tail (repair) from a CRC failure (refuse to open);
- separate flush/compaction workers with Manifest-commit serialization and version rebasing;
- measured before/after evidence with explicit interpretation rules (`BENCHMARK_RESULTS.md`).

## Maintenance rule

When a borrowed idea is implemented, add it here with the source and the adaptation note. When a studied idea is rejected, record why — so the next reader can tell the difference between "not yet" and "considered and declined".
