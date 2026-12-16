# Design decisions and trade-offs

Each section records why a mechanism exists and what was rejected. Rejected alternatives matter as much as the chosen one.

## 1. Leveled compaction rather than tiered compaction

MiniKV uses leveled compaction because it makes point-read amplification and non-overlap invariants in L1+ explicit. L0 may overlap; L1+ candidate lookup can therefore use range ordering rather than scanning every table.

Tiered compaction would reduce write amplification for some workloads but would make the read path and overlap accounting less useful for the project's current measurement focus.

## 2. One immutable MemTable is a design invariant, not a configuration knob

The implementation allows one immutable MemTable. If the active MemTable fills while that immutable table is still flushing, writers stall. Earlier revisions exposed `max_immutable_memtables` even though values other than one were rejected; that fake knob has been removed.

Flush and compaction have independent background workers. SSTable construction may proceed concurrently, while durable Manifest/Version installation is serialized to avoid lost-version updates.

## 3. SSTable block compression

SSTable format v3 records the stored size, uncompressed size, and compression type for every data block. With `CompressionType::kZstd`, the builder compresses each block independently and keeps the compressed representation only when it is smaller than the raw block. CRC32C protects the stored bytes; the reader verifies the checksum before decompression, and the BlockCache stores the decoded block so cache hits do not pay decompression again. Readers remain compatible with v1/v2 tables, which are interpreted as uncompressed.

Compression is disabled by default in `DBOptions` so the repository's historical before/after read and compaction measurements remain comparable. Callers that care about footprint can enable Zstd and choose the compression level. Dictionaries and adaptive per-level policies were deliberately left out because they add tuning state that is not yet backed by a representative workload.

## 4. File I/O and crash consistency

WAL, SSTable, Manifest and Bloom sidecar code share the same short-write/EINTR-safe file-I/O helpers. Durable publication follows write/sync/rename/directory-sync rules where required. Deterministic crash points and reopen validation are used to test those boundaries.

## 5. What was deliberately not added

The current scope does not add Raft, sharding, a second on-disk format for tiered compaction, or a direct-I/O/io_uring backend. Those are substantial independent systems, not check-box features. The project prefers measured depth in the existing read, durability and recovery paths over expanding feature count.
