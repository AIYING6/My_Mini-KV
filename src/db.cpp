#include "minikv/db.h"

#include <algorithm>
#include <cerrno>
#include <filesystem>
#include <iomanip>
#include <unordered_set>
#include <cctype>
#include <limits>
#include <sstream>
#include <system_error>
#include <thread>
#include <utility>
#include <fcntl.h>
#include <unistd.h>

#include "minikv/bloom_filter.h"
#include "minikv/iterator.h"
#include "minikv/compaction_picker.h"
#include "minikv/fault_injection.h"
#include "minikv/file_io.h"

namespace minikv {
namespace fs = std::filesystem;

// Mirrors the WAL per-record payload cap in wal.cpp. Kept as a local constant
// because the write path only needs it for admission control.
constexpr std::size_t kMaxWalPayloadBytes = 64U * 1024U * 1024U;

DB::DB(DBOptions options, std::string directory)
    : options_(options),
      directory_(std::move(directory)),
      memtable_(std::make_shared<MemTable>()),
      block_cache_(std::make_shared<BlockCache>(options_.block_cache_bytes, options_.block_cache_shards)),
      table_cache_(std::make_shared<TableCache>(options_.sstable_table_cache_entries, block_cache_)) {}

DB::~DB() {
    if (initialized_) {
        (void)Close();
    }
}

Status DB::Open(const DBOptions& options, const std::string& directory,
                std::unique_ptr<DB>* db) {
    if (db == nullptr) {
        return Status::InvalidArgument("DB output pointer must not be null");
    }
    if (directory.empty()) {
        return Status::InvalidArgument("Database directory must not be empty");
    }
    if (options.memtable_flush_bytes == 0U || options.sstable_block_bytes < 256U ||
        options.sstable_restart_interval == 0U || options.bloom_bits_per_key == 0U ||
        options.bloom_bits_per_key > 64U || options.l0_compaction_trigger == 0U ||
        options.group_commit_max_writers == 0U ||
        options.group_commit_max_bytes == 0U || options.wal_segment_bytes < 1024U ||
        options.sstable_table_cache_entries == 0U ||
        options.leveled_max_levels < 2U || options.level1_target_bytes == 0U ||
        options.level_size_multiplier < 2U ||
        options.compaction_output_file_bytes < options.sstable_block_bytes) {
        return Status::InvalidArgument(
            "Invalid DBOptions: check flush/SSTable/Bloom/compaction/group-commit settings");
    }

    const Status sstable_options_status = ValidateSSTableOptions(
        SSTableOptions{options.sstable_block_bytes, options.sstable_restart_interval,
                       options.bloom_bits_per_key, options.sstable_compression,
                       options.sstable_zstd_level});
    if (!sstable_options_status.ok()) {
        return sstable_options_status;
    }

    auto instance = std::unique_ptr<DB>(new DB(options, directory));
    Status status = instance->Initialize();
    if (!status.ok()) {
        return status;
    }
    *db = std::move(instance);
    return Status::Ok();
}

Status DB::Initialize() {
    std::error_code error;
    if (!fs::exists(directory_, error)) {
        if (!options_.create_if_missing) {
            return Status::NotFound("Database directory does not exist: " + directory_);
        }
        if (!fs::create_directories(directory_, error) && error) {
            return Status::IOError("Failed to create database directory: " + error.message());
        }
    } else if (error) {
        return Status::IOError("Failed to inspect database directory: " + error.message());
    }
    if (!fs::is_directory(directory_, error) || error) {
        return Status::InvalidArgument("Path is not a database directory: " + directory_);
    }

    Status status = lock_.Acquire(LockPath());
    if (!status.ok()) {
        return status;
    }
    status = Recover();
    if (!status.ok()) {
        (void)lock_.Release();
        return status;
    }
    status = wal_.Open(directory_, options_.wal_segment_bytes);
    if (!status.ok()) {
        (void)lock_.Release();
        return status;
    }
    StartBackgroundWorker();
    initialized_ = true;
    return Status::Ok();
}

Status DB::LoadSSTables() {
    ManifestState state;
    Status status = Manifest::LoadOrCreate(directory_, &state);
    if (!status.ok()) {
        return status;
    }

    table_cache_->Clear();
    std::vector<TableDescriptor> descriptors;
    descriptors.reserve(state.tables.size());
    std::uint64_t max_sequence = 0U;
    for (const auto& manifest_table : state.tables) {
        std::shared_ptr<SSTableReader> reader;
        status = table_cache_->Get(TablePath(manifest_table.file_number),
                                   manifest_table.file_number, &reader);
        if (!status.ok()) {
            return status;
        }
        max_sequence = std::max(max_sequence, reader->meta().largest_sequence);
        descriptors.push_back(
            VersionSet::FromSSTableMeta(reader->meta(), manifest_table.level));
    }

    const std::uint64_t canonical_last = std::max(state.last_sequence, max_sequence);
    Version canonical_version(std::move(descriptors));
    ManifestState canonical_manifest = VersionSet::ToManifestState(
        canonical_version, state.next_file_number, canonical_last);
    {
        std::unique_lock lock(state_mutex_);
        version_set_.Install(canonical_version.tables());
        manifest_state_ = std::move(canonical_manifest);
        next_file_number_ = state.next_file_number;
    }
    last_sequence_ = canonical_last;
    persisted_sequence_ = canonical_last;
    return Status::Ok();
}

Status DB::ReconcileStorageFiles() {
    std::unordered_set<std::string> live;
    {
        std::shared_lock lock(state_mutex_);
        live.reserve(manifest_state_.tables.size() * 2U);
        for (const auto& table : manifest_state_.tables) {
            const std::string base = fs::path(TablePath(table.file_number)).filename().string();
            live.insert(base);
            live.insert(base + ".bloom");
        }
    }

    bool removed_any = false;
    std::error_code error;
    for (const auto& entry : fs::directory_iterator(directory_, error)) {
        if (error) {
            return Status::IOError("Failed to scan database directory: " + error.message());
        }
        if (!entry.is_regular_file(error)) {
            if (error) {
                return Status::IOError("Failed to inspect database file: " + error.message());
            }
            continue;
        }
        const std::string name = entry.path().filename().string();
        const bool six_digit_prefix =
            name.size() >= 10U &&
            std::all_of(name.begin(), name.begin() + 6, [](char c) {
                return std::isdigit(static_cast<unsigned char>(c)) != 0;
            });
        if (!six_digit_prefix) continue;

        const bool final_sst = name.size() == 10U && name.ends_with(".sst");
        const bool bloom = name.size() == 16U && name.ends_with(".sst.bloom");
        const bool stale_temp = name.ends_with(".sst.tmp") ||
                                name.ends_with(".sst.bloom.tmp");
        if ((!final_sst && !bloom && !stale_temp) ||
            ((!stale_temp) && live.contains(name))) {
            continue;
        }
        error.clear();
        if (!fs::remove(entry.path(), error) && error) {
            return Status::IOError("Failed to remove orphan storage file " +
                                   entry.path().string() + ": " + error.message());
        }
        removed_any = true;
    }
    if (removed_any) {
        return SyncDirectory(directory_);
    }
    return Status::Ok();
}

Status DB::Recover() {
    Status status = LoadSSTables();
    if (!status.ok()) {
        return status;
    }

    // The flush path persists a CHECKPOINT alongside the Manifest. Cross-check
    // it here so the extra per-flush fsync buys recovery validation instead of
    // being write-only data. The Manifest remains the source of truth: a
    // missing CHECKPOINT is normal for fresh/legacy databases, but a present
    // checkpoint that disagrees with the Manifest indicates torn metadata.
    CheckpointState checkpoint;
    const Status checkpoint_status = LoadCheckpoint(directory_, &checkpoint);
    if (checkpoint_status.ok()) {
        if (checkpoint.persisted_sequence > persisted_sequence_ ||
            checkpoint.next_file_number > next_file_number_) {
            return Status::Corruption(
                "CHECKPOINT is ahead of MANIFEST; durable metadata is inconsistent");
        }
    } else if (checkpoint_status.code() != StatusCode::kNotFound) {
        return checkpoint_status;
    }

    status = ReconcileStorageFiles();
    if (!status.ok()) {
        return status;
    }

    const std::uint64_t durable_sequence = persisted_sequence_;
    std::uint64_t recovered_max = durable_sequence;
    status = SegmentedWal::Replay(
        directory_, durable_sequence,
        [this, durable_sequence](const WalRecord& record) {
            const auto count = static_cast<std::uint64_t>(record.batch.size());
            if (count == 0U) {
                return Status::Corruption("WAL contains an empty WriteBatch");
            }
            const std::uint64_t end_sequence =
                record.first_sequence + count - 1U;
            if (end_sequence <= durable_sequence) {
                // Background Flush 不再截断共享 WAL。Manifest 已持久化的
                // 历史记录在恢复时跳过，避免重复灌入 MemTable。
                return Status::Ok();
            }
            if (record.first_sequence <= durable_sequence) {
                return Status::Corruption(
                    "Manifest durable sequence falls inside a WAL batch");
            }
            return ApplyBatch(record.batch, record.first_sequence);
        },
        &recovered_max);
    if (!status.ok()) {
        return status;
    }
    last_sequence_ = std::max(durable_sequence, recovered_max);
    return Status::Ok();
}

Status DB::ApplyBatch(const WriteBatch& batch, std::uint64_t first_sequence) {
    std::shared_ptr<MemTable> active;
    {
        std::shared_lock lock(state_mutex_);
        active = memtable_;
    }
    std::uint64_t sequence = first_sequence;
    for (const auto& operation : batch.operations()) {
        if (operation.type == ValueType::kPut) {
            active->Put(operation.key, operation.value, sequence);
        } else if (operation.type == ValueType::kDelete) {
            active->Delete(operation.key, sequence);
        } else {
            return Status::Corruption("Unknown WriteOperation type");
        }
        ++sequence;
    }
    return Status::Ok();
}

Status DB::Put(std::string key, std::string value) {
    WriteBatch batch;
    Status status = batch.Put(std::move(key), std::move(value));
    return status.ok() ? Write(batch) : status;
}

Status DB::Delete(std::string key) {
    WriteBatch batch;
    Status status = batch.Delete(std::move(key));
    return status.ok() ? Write(batch) : status;
}

Status DB::Write(const WriteBatch& batch) {
    if (batch.empty()) {
        return Status::InvalidArgument("WriteBatch must not be empty");
    }

    Writer writer(&batch);
    {
        std::unique_lock queue_lock(writer_queue_mutex_);
        if (!accepting_writes_) {
            return Status::Shutdown("DB is shutting down and no longer accepts writers");
        }
        writer_queue_.push_back(&writer);
        stat_writer_count_.fetch_add(1U, std::memory_order_relaxed);

        for (;;) {
            if (writer.done) {
                return writer.status;
            }
            if (!writer_leader_active_ && !writer_queue_.empty() &&
                writer_queue_.front() == &writer) {
                writer_leader_active_ = true;
                break;
            }
            writer.cv.wait(queue_lock);
        }
    }

    (void)RunWriterLeader(&writer);
    return writer.status;
}

Status DB::RunWriterLeader(Writer* leader) {
    // Only pay the group-commit delay when there is someone to wait for.
    // When this leader is alone in the queue, sleeping just adds latency
    // to a lone writer; when others are already queued, the delay lets
    // them join this group and share one WAL sync.
    if (options_.group_commit_delay_us != 0U) {
        bool has_waiters = false;
        {
            std::lock_guard queue_lock(writer_queue_mutex_);
            has_waiters = writer_queue_.size() > 1U;
        }
        if (has_waiters) {
            std::this_thread::sleep_for(
                std::chrono::microseconds(options_.group_commit_delay_us));
        }
    }

    std::vector<Writer*> group;
    {
        std::lock_guard queue_lock(writer_queue_mutex_);
        if (writer_queue_.empty() || writer_queue_.front() != leader) {
            return Status::Internal("Writer queue leader state is inconsistent");
        }
        std::size_t bytes = 0U;
        std::size_t index = 0U;
        while (index < writer_queue_.size() &&
               group.size() < options_.group_commit_max_writers) {
            Writer* writer = writer_queue_[index];
            const std::size_t writer_bytes = writer->batch->approximate_size();
            // Reject an oversized writer before it enters the group so one bad
            // batch cannot fail the writers already committed to this group.
            // The queue is mutated, so this loop indexes instead of iterating.
            if (writer_bytes > kMaxWalPayloadBytes) {
                writer_queue_.erase(writer_queue_.begin() +
                                    static_cast<std::ptrdiff_t>(index));
                writer->status = Status::InvalidArgument(
                    "WriteBatch payload exceeds the WAL 64 MiB limit");
                writer->done = true;
                writer->cv.notify_one();
                continue;
            }
            if (!group.empty() && bytes + writer_bytes > options_.group_commit_max_bytes) {
                break;
            }
            group.push_back(writer);
            bytes += writer_bytes;
            ++index;
        }
    }

    const Status group_status = CommitWriterGroup(group);

    {
        std::lock_guard queue_lock(writer_queue_mutex_);
        for (Writer* writer : group) {
            if (writer_queue_.empty() || writer_queue_.front() != writer) {
                return Status::Internal("Writer queue pop order is inconsistent");
            }
            writer_queue_.pop_front();
            writer->status = group_status;
            writer->done = true;
            writer->cv.notify_one();
        }
        writer_leader_active_ = false;
        if (!writer_queue_.empty()) {
            writer_queue_.front()->cv.notify_one();
        } else {
            writer_queue_drained_cv_.notify_all();
        }
    }
    return group_status;
}

Status DB::CommitWriterGroup(const std::vector<Writer*>& group) {
    if (group.empty()) {
        return Status::Internal("Group commit received an empty writer group");
    }

    std::unique_lock write_lock(write_mutex_);
    if (closed_) {
        return Status::Shutdown("DB is closed");
    }
    Status status = PrepareForWriteLocked(&write_lock);
    if (!status.ok()) {
        return status;
    }

    WriteBatch merged;
    std::uint64_t operation_count = 0U;
    for (Writer* writer : group) {
        status = merged.Append(*writer->batch);
        if (!status.ok()) {
            return status;
        }
        operation_count += static_cast<std::uint64_t>(writer->batch->size());
    }
    if (last_sequence_ >
        std::numeric_limits<std::uint64_t>::max() - operation_count) {
        return Status::Internal("Sequence number space exhausted");
    }
    const std::uint64_t first_sequence = last_sequence_ + 1U;

    // 一个 Writer group 对应一个 WAL logical record。若进程在 record 中间崩溃，
    // ReplayWal 会把最后不完整 record 当作 crash tail，因此不会出现 group 一半提交。
    status = wal_.Append(first_sequence, merged, SyncMode::kNever);
    if (!status.ok()) {
        return status;
    }
    if (options_.sync_mode == SyncMode::kAlways) {
        status = wal_.Sync();
        if (!status.ok()) {
            return status;
        }
        stat_wal_sync_count_.fetch_add(1U, std::memory_order_relaxed);
    }
    MaybeCrashAt("after_wal_sync");
    status = FaultInjector::Instance().Check("after_wal_sync");
    if (!status.ok()) {
        return status;
    }

    std::uint64_t writer_first = first_sequence;
    for (Writer* writer : group) {
        status = ApplyBatch(*writer->batch, writer_first);
        if (!status.ok()) {
            return status;
        }
        writer_first += static_cast<std::uint64_t>(writer->batch->size());
    }
    last_sequence_ += operation_count;

    stat_group_commit_count_.fetch_add(1U, std::memory_order_relaxed);
    auto update_max = [](std::atomic<std::uint64_t>& target,
                         std::uint64_t value) {
        std::uint64_t current = target.load(std::memory_order_relaxed);
        while (current < value &&
               !target.compare_exchange_weak(current, value,
                                             std::memory_order_relaxed)) {
        }
    };
    update_max(stat_max_group_writers_, static_cast<std::uint64_t>(group.size()));
    update_max(stat_max_group_operations_, operation_count);

    // 已提交 Writer 不因为后台 Flush 失败而被回滚。只负责旋转并异步调度；
    // 后台错误会被 latch，下一批新 Writer 在进入 WAL 前收到失败。
    status = MaybeRotateMemTableLocked();
    if (!status.ok() && status.code() != StatusCode::kBusy) {
        SetBackgroundError(status);
    }
    return Status::Ok();
}

Status DB::PrepareForWriteLocked(std::unique_lock<std::mutex>* write_lock) {
    (void)write_lock;
    Status background = background_status();
    if (!background.ok()) {
        return background;
    }

    for (;;) {
        bool active_over_limit = false;
        bool has_immutable = false;
        {
            std::shared_lock state_lock(state_mutex_);
            active_over_limit =
                memtable_->approximate_memory_usage() >= options_.memtable_flush_bytes;
            has_immutable = immutable_memtable_ != nullptr;
        }
        if (!active_over_limit) {
            return Status::Ok();
        }
        if (!has_immutable) {
            return RotateMemTableLocked();
        }

        // 单 immutable 已占用，而新的 mutable 又到上限：必须 Backpressure。
        const auto stall_begin = std::chrono::steady_clock::now();
        stat_write_stall_count_.fetch_add(1U, std::memory_order_relaxed);
        RequestFlush();
        std::unique_lock background_lock(background_mutex_);
        background_idle_cv_.wait(background_lock, [this] {
            if (!background_error_.ok()) {
                return true;
            }
            std::shared_lock state_lock(state_mutex_);
            return immutable_memtable_ == nullptr;
        });
        const auto stall_end = std::chrono::steady_clock::now();
        stat_write_stall_micros_.fetch_add(
            static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(
                    stall_end - stall_begin)
                    .count()),
            std::memory_order_relaxed);
        if (!background_error_.ok()) {
            return background_error_;
        }
    }
}

Status DB::MaybeRotateMemTableLocked() {
    bool should_rotate = false;
    bool has_immutable = false;
    {
        std::shared_lock state_lock(state_mutex_);
        should_rotate =
            memtable_->approximate_memory_usage() >= options_.memtable_flush_bytes;
        has_immutable = immutable_memtable_ != nullptr;
    }
    if (!should_rotate) {
        return Status::Ok();
    }
    if (has_immutable) {
        return Status::Busy("Immutable MemTable is being flushed in the background");
    }
    return RotateMemTableLocked();
}

Status DB::RotateMemTableLocked() {
    {
        std::unique_lock state_lock(state_mutex_);
        if (immutable_memtable_ != nullptr) {
            return Status::Busy("Only one immutable MemTable may exist at a time");
        }
        if (memtable_->size() == 0U) {
            return Status::Ok();
        }
        immutable_memtable_ = memtable_;
        memtable_ = std::make_shared<MemTable>();
    }
    RequestFlush();
    return Status::Ok();
}

Status DB::ValidateSnapshot(const Snapshot& snapshot) const {
    if (!snapshot.BelongsTo(snapshot_registry_.get())) {
        return Status::InvalidArgument("Snapshot does not belong to this DB");
    }
    return Status::Ok();
}

std::shared_ptr<const Snapshot> DB::GetSnapshot() const {
    std::lock_guard lock(write_mutex_);
    if (closed_) {
        return nullptr;
    }
    return snapshot_registry_->Acquire(last_sequence_);
}

std::size_t DB::active_snapshot_count() const {
    return snapshot_registry_->size();
}

Status DB::Get(std::string_view key, std::string* value) const {
    return GetAtSequence(key, value, std::numeric_limits<std::uint64_t>::max());
}

Status DB::Get(std::string_view key, std::string* value,
               const Snapshot& snapshot) const {
    Status status = ValidateSnapshot(snapshot);
    if (!status.ok()) {
        return status;
    }
    return GetAtSequence(key, value, snapshot.sequence());
}

Status DB::GetAtSequence(std::string_view key, std::string* value,
                         std::uint64_t snapshot_sequence) const {
    if (value == nullptr) {
        return Status::InvalidArgument("value output must not be null");
    }

    std::shared_ptr<MemTable> active;
    std::shared_ptr<MemTable> immutable;
    std::shared_ptr<const Version> version;
    std::vector<std::pair<const TableDescriptor*, std::shared_ptr<SSTableReader>>>
        disk_candidates;
    {
        std::shared_lock lock(state_mutex_);
        active = memtable_;
        immutable = immutable_memtable_;
        version = version_set_.current();
        const auto candidates = version->LookupCandidates(key);
        disk_candidates.reserve(candidates.size());
        for (const TableDescriptor* table : candidates) {
            std::shared_ptr<SSTableReader> reader;
            Status status = table_cache_->Get(TablePath(table->file_number),
                                              table->file_number, &reader);
            if (!status.ok()) {
                return status;
            }
            disk_candidates.emplace_back(table, std::move(reader));
        }
    }

    GetResult best;
    auto consider = [&best, snapshot_sequence](const GetResult& candidate) {
        if (candidate.found && candidate.sequence <= snapshot_sequence &&
            (!best.found || candidate.sequence > best.sequence)) {
            best = candidate;
        }
    };
    consider(active->Get(key, snapshot_sequence));
    if (immutable != nullptr) {
        consider(immutable->Get(key, snapshot_sequence));
    }
    for (const auto& [table, reader] : disk_candidates) {
        if (table->smallest_sequence > snapshot_sequence) continue;
        Status status;
        const GetResult candidate = reader->Get(key, snapshot_sequence, &status);
        if (!status.ok()) return status;
        consider(candidate);
    }

    if (!best.found || best.tombstone) {
        return Status::NotFound("Key does not exist in this snapshot");
    }
    *value = best.value;
    return Status::Ok();
}


Status DB::Scan(std::string_view begin, std::string_view end,
                std::vector<ScanEntry>* result, std::size_t limit) const {
    return ScanAtSequence(begin, end, result,
                          std::numeric_limits<std::uint64_t>::max(), limit);
}

Status DB::Scan(std::string_view begin, std::string_view end,
                std::vector<ScanEntry>* result, const Snapshot& snapshot,
                std::size_t limit) const {
    Status status = ValidateSnapshot(snapshot);
    if (!status.ok()) {
        return status;
    }
    return ScanAtSequence(begin, end, result, snapshot.sequence(), limit);
}

Status DB::ScanAtSequence(std::string_view begin, std::string_view end,
                          std::vector<ScanEntry>* result,
                          std::uint64_t snapshot_sequence,
                          std::size_t limit) const {
    if (result == nullptr) {
        return Status::InvalidArgument("result output must not be null");
    }
    result->clear();
    if (!end.empty() && begin >= end) {
        return Status::InvalidArgument("SCAN requires begin < end");
    }

    std::shared_ptr<MemTable> active;
    std::shared_ptr<MemTable> immutable;
    std::shared_ptr<const Version> version;
    std::vector<std::shared_ptr<SSTableReader>> disk_readers;
    {
        std::shared_lock lock(state_mutex_);
        active = memtable_;
        immutable = immutable_memtable_;
        version = version_set_.current();
        disk_readers.reserve(version->tables().size());
        for (const auto& table : version->tables()) {
            if (table.smallest_sequence > snapshot_sequence) continue;
            if (!end.empty() && !table.smallest_key.empty() && table.smallest_key >= end) continue;
            if (!table.largest_key.empty() && table.largest_key < begin) continue;
            std::shared_ptr<SSTableReader> reader;
            Status status = table_cache_->Get(TablePath(table.file_number),
                                              table.file_number, &reader);
            if (!status.ok()) return status;
            disk_readers.push_back(std::move(reader));
        }
    }

    std::vector<std::unique_ptr<InternalIterator>> children;
    children.push_back(std::make_unique<VectorIterator>(
        active->Scan(begin, end, snapshot_sequence, 0U)));
    if (immutable != nullptr) {
        children.push_back(std::make_unique<VectorIterator>(
            immutable->Scan(begin, end, snapshot_sequence, 0U)));
    }
    for (const auto& reader : disk_readers) {
        // The MergingIterator constructor re-seeks every child to its first
        // entry, so pre-positioning here would be discarded. The merged Seek
        // below is what actually establishes the lower bound; children are
        // only constructed and wrapped here.
        children.push_back(std::make_unique<SnapshotFilterIterator>(
            std::make_unique<SSTableIterator>(reader), snapshot_sequence));
    }

    MergingIterator merged(std::move(children));
    merged.Seek(begin);
    if (!merged.status().ok()) {
        return merged.status();
    }
    while (merged.Valid()) {
        // MemTable children arrive pre-clipped to [begin, end), but SSTable
        // children span their whole file; this is the single place the upper
        // bound is enforced for every layer.
        if (!end.empty() && merged.key() >= end) {
            break;
        }
        const MemEntry& entry = merged.entry();
        if (!entry.tombstone) {
            result->push_back(
                ScanEntry{std::string(merged.key()), entry.value, entry.sequence});
            if (limit != 0U && result->size() >= limit) {
                break;
            }
        }
        merged.Next();
        if (!merged.status().ok()) {
            return merged.status();
        }
    }
    return Status::Ok();
}

std::vector<ScanEntry> DB::Scan(std::string_view begin, std::string_view end,
                                std::size_t limit) const {
    std::vector<ScanEntry> result;
    (void)Scan(begin, end, &result, limit);
    return result;
}

Status DB::ScanReverse(std::string_view begin, std::string_view end,
                       std::vector<ScanEntry>* result, std::size_t limit) const {
    return ScanReverseAtSequence(begin, end, result,
                                 std::numeric_limits<std::uint64_t>::max(), limit);
}

Status DB::ScanReverse(std::string_view begin, std::string_view end,
                       std::vector<ScanEntry>* result, const Snapshot& snapshot,
                       std::size_t limit) const {
    Status status = ValidateSnapshot(snapshot);
    if (!status.ok()) {
        return status;
    }
    return ScanReverseAtSequence(begin, end, result, snapshot.sequence(), limit);
}

std::vector<ScanEntry> DB::ScanReverse(std::string_view begin, std::string_view end,
                                       std::size_t limit) const {
    std::vector<ScanEntry> result;
    (void)ScanReverse(begin, end, &result, limit);
    return result;
}

Status DB::ScanReverseAtSequence(std::string_view begin, std::string_view end,
                                 std::vector<ScanEntry>* result,
                                 std::uint64_t snapshot_sequence,
                                 std::size_t limit) const {
    if (result == nullptr) {
        return Status::InvalidArgument("result output must not be null");
    }
    result->clear();
    if (!end.empty() && begin >= end) {
        return Status::InvalidArgument("SCAN_REVERSE requires begin < end");
    }

    std::shared_ptr<MemTable> active;
    std::shared_ptr<MemTable> immutable;
    std::shared_ptr<const Version> version;
    std::vector<std::shared_ptr<SSTableReader>> disk_readers;
    {
        std::shared_lock lock(state_mutex_);
        active = memtable_;
        immutable = immutable_memtable_;
        version = version_set_.current();
        disk_readers.reserve(version->tables().size());
        for (const auto& table : version->tables()) {
            if (table.smallest_sequence > snapshot_sequence) continue;
            if (!end.empty() && !table.smallest_key.empty() && table.smallest_key >= end) continue;
            if (!table.largest_key.empty() && table.largest_key < begin) continue;
            std::shared_ptr<SSTableReader> reader;
            Status status = table_cache_->Get(TablePath(table.file_number),
                                              table.file_number, &reader);
            if (!status.ok()) return status;
            disk_readers.push_back(std::move(reader));
        }
    }

    // MemTables already return a range-clipped, fully materialised view; the
    // VectorIterator wrapping it is bidirectional out of the box.
    std::vector<std::unique_ptr<InternalIterator>> children;
    children.push_back(std::make_unique<VectorIterator>(
        active->Scan(begin, end, snapshot_sequence, 0U)));
    if (immutable != nullptr) {
        children.push_back(std::make_unique<VectorIterator>(
            immutable->Scan(begin, end, snapshot_sequence, 0U)));
    }
    // SSTables are lazy and block-paged. As in the forward path, the
    // MergingIterator constructor re-seeks children, so positioning is left to
    // the merged SeekForPrev/SeekToLast below.
    for (const auto& reader : disk_readers) {
        children.push_back(std::make_unique<SnapshotFilterIterator>(
            std::make_unique<SSTableIterator>(reader), snapshot_sequence));
    }

    MergingIterator merged(std::move(children));
    // Anchor at the greatest key strictly below `end`. An empty `end` means no
    // upper bound, so start from the very last key; SeekForPrev("") would
    // instead land before the first key and yield nothing.
    if (end.empty()) {
        merged.SeekToLast();
    } else {
        merged.SeekForPrev(end);
    }
    if (!merged.status().ok()) {
        return merged.status();
    }
    // `end` is exclusive. SeekForPrev lands on the greatest key <= end; if that
    // landed key is >= end (only possible when a child's Seek clamped exactly
    // onto it), step back once so the cursor is strictly inside the range.
    if (merged.Valid() && !end.empty() && merged.key() >= end) {
        merged.Prev();
        if (!merged.status().ok()) {
            return merged.status();
        }
    }

    while (merged.Valid()) {
        if (!begin.empty() && merged.key() < begin) break;
        const MemEntry& entry = merged.entry();
        if (!entry.tombstone) {
            result->push_back(
                ScanEntry{std::string(merged.key()), entry.value, entry.sequence});
            if (limit != 0U && result->size() >= limit) {
                break;
            }
        }
        merged.Prev();
        if (!merged.status().ok()) {
            return merged.status();
        }
    }
    return Status::Ok();
}

std::size_t DB::memtable_entries() const {
    std::shared_ptr<MemTable> active;
    {
        std::shared_lock lock(state_mutex_);
        active = memtable_;
    }
    return active->size();
}

std::size_t DB::immutable_memtable_entries() const {
    std::shared_ptr<MemTable> immutable;
    {
        std::shared_lock lock(state_mutex_);
        immutable = immutable_memtable_;
    }
    return immutable == nullptr ? 0U : immutable->size();
}

std::size_t DB::approximate_memory_usage() const {
    std::shared_ptr<MemTable> active;
    std::shared_ptr<MemTable> immutable;
    {
        std::shared_lock lock(state_mutex_);
        active = memtable_;
        immutable = immutable_memtable_;
    }
    return active->approximate_memory_usage() +
           (immutable == nullptr ? 0U : immutable->approximate_memory_usage());
}

std::size_t DB::sstable_count() const {
    std::shared_lock lock(state_mutex_);
    return version_set_.current()->size();
}

std::size_t DB::level_file_count(std::uint32_t level) const {
    std::shared_lock lock(state_mutex_);
    return version_set_.current()->LevelFileCount(level);
}

std::uint64_t DB::compaction_count() const {
    return compaction_count_.load(std::memory_order_relaxed);
}

BlockCacheStats DB::block_cache_stats() const {
    return block_cache_ == nullptr ? BlockCacheStats{} : block_cache_->stats();
}

std::size_t DB::table_cache_entries() const {
    return table_cache_ == nullptr ? 0U : table_cache_->size();
}

DBRuntimeStats DB::runtime_stats() const {
    DBRuntimeStats stats;
    stats.writer_count = stat_writer_count_.load(std::memory_order_relaxed);
    stats.group_commit_count = stat_group_commit_count_.load(std::memory_order_relaxed);
    stats.wal_sync_count = stat_wal_sync_count_.load(std::memory_order_relaxed);
    stats.max_group_writers = stat_max_group_writers_.load(std::memory_order_relaxed);
    stats.max_group_operations = stat_max_group_operations_.load(std::memory_order_relaxed);
    stats.background_flush_count =
        stat_background_flush_count_.load(std::memory_order_relaxed);
    stats.background_compaction_count =
        stat_background_compaction_count_.load(std::memory_order_relaxed);
    stats.write_stall_count = stat_write_stall_count_.load(std::memory_order_relaxed);
    stats.write_stall_micros = stat_write_stall_micros_.load(std::memory_order_relaxed);
    return stats;
}

std::string DB::LockPath() const {
    return (fs::path(directory_) / "LOCK").string();
}

std::string DB::TablePath(std::uint64_t file_number) const {
    std::ostringstream name;
    name << std::setw(6) << std::setfill('0') << file_number << ".sst";
    return (fs::path(directory_) / name.str()).string();
}

}  // namespace minikv
