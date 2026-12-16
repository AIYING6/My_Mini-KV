#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "minikv/block_cache.h"
#include "minikv/file_lock.h"
#include "minikv/manifest.h"
#include "minikv/memtable.h"
#include "minikv/snapshot.h"
#include "minikv/sstable.h"
#include "minikv/status.h"
#include "minikv/table_cache.h"
#include "minikv/version_set.h"
#include "minikv/wal.h"
#include "minikv/segmented_wal.h"
#include "minikv/write_batch.h"

namespace minikv {

struct DBOptions {
    SyncMode sync_mode{SyncMode::kAlways};
    bool create_if_missing{true};
    std::size_t memtable_flush_bytes{4U * 1024U * 1024U};
    std::size_t sstable_block_bytes{4U * 1024U};
    std::size_t sstable_restart_interval{16U};
    std::size_t bloom_bits_per_key{10U};
    CompressionType sstable_compression{CompressionType::kNone};
    int sstable_zstd_level{3};
    std::size_t block_cache_bytes{8U * 1024U * 1024U};
    std::size_t block_cache_shards{16U};
    // Bounds steady-state open SSTable readers / file descriptors.
    std::size_t sstable_table_cache_entries{256U};
    std::size_t l0_compaction_trigger{4U};

    // Writer queue / group commit.
    std::size_t group_commit_max_writers{32U};
    std::size_t group_commit_max_bytes{1U * 1024U * 1024U};
    std::uint64_t group_commit_delay_us{200U};

    // The implementation intentionally keeps at most one immutable MemTable.
    // When the active MemTable fills while that table is flushing, writers stall.

    // Rotate WAL segments after this size. Minimum 1 KiB.
    std::size_t wal_segment_bytes{4U * 1024U * 1024U};

    // Leveled-compaction picker knobs.
    std::uint32_t leveled_max_levels{4U};
    std::uint64_t level1_target_bytes{4ULL * 1024ULL * 1024ULL};
    std::uint64_t level_size_multiplier{10U};
    // Target size for each compaction output SSTable. Splitting only occurs at
    // user-key boundaries so all MVCC versions for one key remain together.
    std::uint64_t compaction_output_file_bytes{64ULL * 1024ULL * 1024ULL};

    // Test-only fault window. Zero in normal use; non-zero values make stall/drain races reproducible.
    std::uint64_t background_test_delay_us{0U};
};

struct ScanEntry {
    std::string key;
    std::string value;
    std::uint64_t sequence{0U};
};

struct DBRuntimeStats {
    std::uint64_t writer_count{0U};
    std::uint64_t group_commit_count{0U};
    std::uint64_t wal_sync_count{0U};
    std::uint64_t max_group_writers{0U};
    std::uint64_t max_group_operations{0U};
    std::uint64_t background_flush_count{0U};
    std::uint64_t background_compaction_count{0U};
    std::uint64_t write_stall_count{0U};
    std::uint64_t write_stall_micros{0U};
};

/**
 * Single-node LSM database with snapshot reads and concurrent-write support.
 *
 * The write path includes a writer queue with group commit, background flush and
 * compaction, write-stall backpressure, background-error latching, and graceful
 * shutdown/drain semantics.  The storage engine also includes leveled
 * compaction, Arena-backed memtables, lazy SSTable iterators and a small TCP
 * service surface.
 *
 * Deliberate non-goals include full transactions, production `io_uring`/SPDK
 * I/O paths, replication and Raft.
 */
class DB final {
  public:
    static Status Open(const DBOptions& options, const std::string& directory,
                       std::unique_ptr<DB>* db);

    ~DB();

    DB(const DB&) = delete;
    DB& operator=(const DB&) = delete;

    Status Put(std::string key, std::string value);
    Status Delete(std::string key);
    Status Write(const WriteBatch& batch);
    Status Get(std::string_view key, std::string* value) const;
    Status Get(std::string_view key, std::string* value,
               const Snapshot& snapshot) const;

    [[nodiscard]] std::shared_ptr<const Snapshot> GetSnapshot() const;
    [[nodiscard]] std::size_t active_snapshot_count() const;

    Status Scan(std::string_view begin, std::string_view end,
                std::vector<ScanEntry>* result,
                std::size_t limit = 0U) const;
    [[nodiscard]] std::vector<ScanEntry> Scan(std::string_view begin,
                                              std::string_view end,
                                              std::size_t limit = 0U) const;
    Status Scan(std::string_view begin, std::string_view end,
                std::vector<ScanEntry>* result, const Snapshot& snapshot,
                std::size_t limit = 0U) const;

    /**
     * Reverse range scan: emits keys in [begin, end) in DESCENDING key order,
     * reading the view as of the given snapshot (latest committed state when
     * no snapshot is supplied). Tombstoned keys are suppressed exactly as in
     * Scan. Output is the exact reverse of Scan on the same view.
     *
     * `limit` counts from the HIGH end of the range: ScanReverse("", "", 5)
     * returns the five largest live keys, whereas Scan("", "", 5) returns the
     * five smallest. This is the pagination primitive Scan cannot express.
     *
     * An empty `end` means "no upper bound"; an empty `begin` means "no lower
     * bound". If begin >= end (both non-empty), InvalidArgument is returned.
     */
    Status ScanReverse(std::string_view begin, std::string_view end,
                       std::vector<ScanEntry>* result,
                       std::size_t limit = 0U) const;
    [[nodiscard]] std::vector<ScanEntry> ScanReverse(std::string_view begin,
                                                     std::string_view end,
                                                     std::size_t limit = 0U) const;
    Status ScanReverse(std::string_view begin, std::string_view end,
                       std::vector<ScanEntry>* result, const Snapshot& snapshot,
                       std::size_t limit = 0U) const;

    /** Flushes the active MemTable that existed when the call began. */
    Status Flush();
    /** Flushes prior writes, requests a full background compaction, and waits for completion. */
    Status Compact();
    Status Close();

    [[nodiscard]] std::uint64_t last_sequence() const noexcept;
    [[nodiscard]] std::size_t memtable_entries() const;
    [[nodiscard]] std::size_t immutable_memtable_entries() const;
    [[nodiscard]] std::size_t approximate_memory_usage() const;
    [[nodiscard]] std::size_t sstable_count() const;
    [[nodiscard]] std::size_t level_file_count(std::uint32_t level) const;
    [[nodiscard]] std::uint64_t compaction_count() const;
    [[nodiscard]] BlockCacheStats block_cache_stats() const;
    [[nodiscard]] std::size_t table_cache_entries() const;
    [[nodiscard]] DBRuntimeStats runtime_stats() const;
    [[nodiscard]] Status background_status() const;
    [[nodiscard]] const std::string& directory() const noexcept {
        return directory_;
    }

  private:
    struct Writer {
        explicit Writer(const WriteBatch* batch_in) : batch(batch_in) {}
        const WriteBatch* batch{nullptr};
        Status status{Status::Ok()};
        bool done{false};
        std::condition_variable cv;
    };

    DB(DBOptions options, std::string directory);

    Status Initialize();
    Status Recover();
    Status LoadSSTables();
    Status ReconcileStorageFiles();
    Status ApplyBatch(const WriteBatch& batch, std::uint64_t first_sequence);
    Status GetAtSequence(std::string_view key, std::string* value,
                         std::uint64_t snapshot_sequence) const;
    Status ScanAtSequence(std::string_view begin, std::string_view end,
                          std::vector<ScanEntry>* result,
                          std::uint64_t snapshot_sequence,
                          std::size_t limit) const;
    Status ScanReverseAtSequence(std::string_view begin, std::string_view end,
                                 std::vector<ScanEntry>* result,
                                 std::uint64_t snapshot_sequence,
                                 std::size_t limit) const;
    Status ValidateSnapshot(const Snapshot& snapshot) const;

    // Writer queue / group commit.
    Status RunWriterLeader(Writer* leader);
    Status CommitWriterGroup(const std::vector<Writer*>& group);
    Status PrepareForWriteLocked(std::unique_lock<std::mutex>* write_lock);
    Status MaybeRotateMemTableLocked();
    Status RotateMemTableLocked();

    // Background Worker.
    void StartBackgroundWorker();
    void FlushBackgroundLoop();
    void CompactionBackgroundLoop();
    Status FlushImmutableBackground();
    Status CompactAllBackground();
    void RequestFlush();
    void RequestCompaction();
    Status WaitForFlushDrain();
    Status WaitForCompactionDrain();
    void SetBackgroundError(const Status& status);
    [[nodiscard]] bool HasBackgroundWorkLocked() const;
    [[nodiscard]] std::uint64_t ReserveFileNumber();

    [[nodiscard]] std::string LockPath() const;
    [[nodiscard]] std::string TablePath(std::uint64_t file_number) const;

    DBOptions options_;
    std::string directory_;
    FileLock lock_;
    SegmentedWal wal_;
    // Failed DB::Open() has no background workers. Its destructor must not
    // enter Close()'s flush-drain wait or it can wait forever.
    bool initialized_{false};

    mutable std::shared_mutex state_mutex_;
    std::shared_ptr<MemTable> memtable_;
    std::shared_ptr<MemTable> immutable_memtable_;
    VersionSet version_set_;
    std::shared_ptr<BlockCache> block_cache_;
    std::shared_ptr<TableCache> table_cache_;
    std::shared_ptr<SnapshotRegistry> snapshot_registry_{
        std::make_shared<SnapshotRegistry>()};
    ManifestState manifest_state_;
    std::uint64_t next_file_number_{1U};

    // WAL append, sequence allocation, and mutable-MemTable rotation remain serialized.
    mutable std::mutex write_mutex_;
    std::uint64_t last_sequence_{0U};
    std::uint64_t persisted_sequence_{0U};
    std::atomic<std::uint64_t> compaction_count_{0U};
    std::atomic<bool> closed_{false};
    // Serializes explicit/destructor Close() calls so shutdown remains
    // idempotent even if multiple owners race to close the DB.
    mutable std::mutex close_mutex_;

    // The writer-queue lock only elects the leader; WAL/MemTable mutation uses write_mutex_.
    mutable std::mutex writer_queue_mutex_;
    std::deque<Writer*> writer_queue_;
    bool writer_leader_active_{false};
    bool accepting_writes_{true};
    std::condition_variable writer_queue_drained_cv_;

    // Flush and compaction have independent workers; Manifest/Version installation is serialized.
    mutable std::mutex background_mutex_;
    std::condition_variable background_cv_;
    std::condition_variable background_idle_cv_;
    std::thread flush_background_thread_;
    std::thread compaction_background_thread_;
    // Flush and compaction may build files concurrently, but durable Manifest /
    // Version installation remains serialized to avoid lost-version updates.
    mutable std::mutex manifest_commit_mutex_;
    bool background_stop_{false};
    bool background_flush_requested_{false};
    bool background_compaction_requested_{false};
    bool background_flush_running_{false};
    bool background_compaction_running_{false};
    Status background_error_{Status::Ok()};

    // Statistics only; these counters do not participate in correctness.
    std::atomic<std::uint64_t> stat_writer_count_{0U};
    std::atomic<std::uint64_t> stat_group_commit_count_{0U};
    std::atomic<std::uint64_t> stat_wal_sync_count_{0U};
    std::atomic<std::uint64_t> stat_max_group_writers_{0U};
    std::atomic<std::uint64_t> stat_max_group_operations_{0U};
    std::atomic<std::uint64_t> stat_background_flush_count_{0U};
    std::atomic<std::uint64_t> stat_background_compaction_count_{0U};
    std::atomic<std::uint64_t> stat_write_stall_count_{0U};
    std::atomic<std::uint64_t> stat_write_stall_micros_{0U};
};

}  // namespace minikv
