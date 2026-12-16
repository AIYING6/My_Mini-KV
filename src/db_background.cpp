#include "minikv/db.h"

#include <algorithm>
#include <filesystem>
#include <thread>
#include <utility>

#include "minikv/bloom_filter.h"
#include "minikv/compaction_picker.h"
#include "minikv/fault_injection.h"
#include "minikv/file_io.h"
#include "minikv/iterator.h"

namespace minikv {
namespace fs = std::filesystem;
namespace {

std::vector<std::string> UniqueBloomKeys(
    const std::vector<std::pair<std::string, MemEntry>>& entries) {
    std::vector<std::string> keys;
    keys.reserve(entries.size());
    for (const auto& [key, entry] : entries) {
        (void)entry;
        if (keys.empty() || keys.back() != key) {
            keys.push_back(key);
        }
    }
    return keys;
}

Status WriteBloomSidecar(
    const std::string& table_path,
    const std::vector<std::pair<std::string, MemEntry>>& entries,
    std::size_t bits_per_key) {
    return WriteBloomFileAtomic(table_path + ".bloom", UniqueBloomKeys(entries),
                                bits_per_key);
}

}  // namespace

void DB::StartBackgroundWorker() {
    flush_background_thread_ = std::thread([this] { FlushBackgroundLoop(); });
    compaction_background_thread_ =
        std::thread([this] { CompactionBackgroundLoop(); });
}

bool DB::HasBackgroundWorkLocked() const {
    return background_flush_requested_ || background_compaction_requested_ ||
           background_flush_running_ || background_compaction_running_;
}

std::uint64_t DB::ReserveFileNumber() {
    std::unique_lock lock(state_mutex_);
    return next_file_number_++;
}

void DB::RequestFlush() {
    {
        std::lock_guard lock(background_mutex_);
        if (!background_stop_ && background_error_.ok()) {
            background_flush_requested_ = true;
        }
    }
    background_cv_.notify_all();
}

void DB::RequestCompaction() {
    {
        std::lock_guard lock(background_mutex_);
        if (!background_stop_ && background_error_.ok()) {
            background_compaction_requested_ = true;
        }
    }
    background_cv_.notify_all();
}

void DB::SetBackgroundError(const Status& status) {
    if (status.ok()) return;
    {
        std::lock_guard lock(background_mutex_);
        if (background_error_.ok()) background_error_ = status;
    }
    background_idle_cv_.notify_all();
    background_cv_.notify_all();
}

Status DB::background_status() const {
    std::lock_guard lock(background_mutex_);
    return background_error_;
}

void DB::FlushBackgroundLoop() {
    for (;;) {
        {
            std::unique_lock lock(background_mutex_);
            background_cv_.wait(lock, [this] {
                return background_stop_ || background_flush_requested_ ||
                       !background_error_.ok();
            });
            if (background_stop_ && !background_flush_requested_) break;
            if (!background_error_.ok()) {
                background_flush_requested_ = false;
                background_idle_cv_.notify_all();
                continue;
            }
            background_flush_requested_ = false;
            background_flush_running_ = true;
        }
        if (options_.background_test_delay_us != 0U) {
            std::this_thread::sleep_for(
                std::chrono::microseconds(options_.background_test_delay_us));
        }
        const Status status = FlushImmutableBackground();
        {
            std::lock_guard lock(background_mutex_);
            background_flush_running_ = false;
            if (!status.ok() && background_error_.ok()) background_error_ = status;
        }
        background_idle_cv_.notify_all();
        background_cv_.notify_all();
    }
    background_idle_cv_.notify_all();
}

void DB::CompactionBackgroundLoop() {
    for (;;) {
        {
            std::unique_lock lock(background_mutex_);
            background_cv_.wait(lock, [this] {
                return background_stop_ || background_compaction_requested_ ||
                       !background_error_.ok();
            });
            if (background_stop_ && !background_compaction_requested_) break;
            if (!background_error_.ok()) {
                background_compaction_requested_ = false;
                background_idle_cv_.notify_all();
                continue;
            }
            background_compaction_requested_ = false;
            background_compaction_running_ = true;
        }
        if (options_.background_test_delay_us != 0U) {
            std::this_thread::sleep_for(
                std::chrono::microseconds(options_.background_test_delay_us));
        }
        const Status status = CompactAllBackground();
        {
            std::lock_guard lock(background_mutex_);
            background_compaction_running_ = false;
            if (!status.ok() && background_error_.ok()) background_error_ = status;
        }
        background_idle_cv_.notify_all();
        background_cv_.notify_all();
    }
    background_idle_cv_.notify_all();
}

Status DB::FlushImmutableBackground() {
    std::shared_ptr<MemTable> immutable;
    {
        std::shared_lock lock(state_mutex_);
        immutable = immutable_memtable_;
    }
    if (immutable == nullptr || immutable->size() == 0U) return Status::Ok();

    const std::uint64_t file_number = ReserveFileNumber();
    const auto entries = immutable->AllVersions();
    std::uint64_t immutable_max_sequence = 0U;
    for (const auto& [key, entry] : entries) {
        (void)key;
        immutable_max_sequence = std::max(immutable_max_sequence, entry.sequence);
    }

    SSTableMeta built_meta;
    Status status = BuildSSTableAtomic(
        TablePath(file_number), file_number, entries,
        SSTableOptions{options_.sstable_block_bytes,
                       options_.sstable_restart_interval,
                       options_.bloom_bits_per_key,
                       options_.sstable_compression,
                       options_.sstable_zstd_level},
        &built_meta);
    if (!status.ok()) return status;
    MaybeCrashAt("after_sstable_build");
    status = FaultInjector::Instance().Check("after_sstable_build");
    if (!status.ok()) return status;
    status = WriteBloomSidecar(built_meta.path, entries, options_.bloom_bits_per_key);
    if (!status.ok()) return status;

    std::shared_ptr<SSTableReader> reader;
    status = SSTableReader::Open(built_meta.path, file_number, &reader, block_cache_);
    if (!status.ok()) return status;

    // File construction above is concurrent with compaction. Durable metadata
    // installation is serialized and rebased on the latest Version so a flush
    // cannot overwrite a concurrently committed compaction (or vice versa).
    std::lock_guard manifest_lock(manifest_commit_mutex_);
    std::shared_ptr<const Version> latest_version;
    std::uint64_t new_persisted = 0U;
    std::uint64_t manifest_next_file = 0U;
    {
        std::shared_lock lock(state_mutex_);
        if (immutable_memtable_ != immutable) {
            return Status::Internal("Immutable MemTable changed during background flush");
        }
        latest_version = version_set_.current();
        new_persisted = std::max(persisted_sequence_, immutable_max_sequence);
        manifest_next_file = next_file_number_;
    }
    std::vector<TableDescriptor> new_tables = latest_version->tables();
    new_tables.push_back(VersionSet::FromSSTableMeta(built_meta, 0U));
    Version next_version(std::move(new_tables));
    ManifestState new_manifest = VersionSet::ToManifestState(
        next_version, manifest_next_file, new_persisted);

    MaybeCrashAt("before_manifest_save");
    status = FaultInjector::Instance().Check("before_manifest_save");
    if (!status.ok()) return status;
    status = Manifest::Save(directory_, new_manifest);
    if (!status.ok()) return status;
    MaybeCrashAt("after_manifest_save");
    status = FaultInjector::Instance().Check("after_manifest_save");
    if (!status.ok()) return status;
    status = SaveCheckpointAtomic(
        directory_, CheckpointState{new_persisted, manifest_next_file,
                                    wal_.active_segment() + 1U});
    if (!status.ok()) return status;
    MaybeCrashAt("before_wal_reclaim");
    status = FaultInjector::Instance().Check("before_wal_reclaim");
    if (!status.ok()) return status;
    status = wal_.Reclaim(new_persisted);
    if (!status.ok()) return status;

    {
        std::unique_lock lock(state_mutex_);
        if (immutable_memtable_ != immutable) {
            return Status::Internal("Immutable MemTable changed during flush commit");
        }
        table_cache_->Insert(std::move(reader));
        version_set_.Install(next_version.tables());
        immutable_memtable_.reset();
        manifest_state_ = std::move(new_manifest);
        persisted_sequence_ = new_persisted;
    }
    stat_background_flush_count_.fetch_add(1U, std::memory_order_relaxed);

    std::shared_ptr<const Version> installed;
    {
        std::shared_lock lock(state_mutex_);
        installed = version_set_.current();
    }
    if (installed->LevelFileCount(0U) >= options_.l0_compaction_trigger) {
        RequestCompaction();
    }
    return Status::Ok();
}

Status DB::CompactAllBackground() {
    std::shared_ptr<const Version> current_version;
    {
        std::shared_lock lock(state_mutex_);
        current_version = version_set_.current();
    }
    if (current_version->size() == 0U) return Status::Ok();

    CompactionPicker picker(LeveledCompactionOptions{
        options_.leveled_max_levels, options_.l0_compaction_trigger,
        options_.level1_target_bytes, options_.level_size_multiplier});
    const auto plan = picker.Pick(*current_version);
    std::vector<TableDescriptor> inputs;
    std::uint32_t output_level = 1U;
    bool bottommost = true;
    if (plan.has_value()) {
        inputs = plan->source_inputs;
        inputs.insert(inputs.end(), plan->target_inputs.begin(), plan->target_inputs.end());
        output_level = plan->target_level;
        bottommost = plan->bottommost_for_range;
    } else {
        inputs = current_version->tables();
        for (const auto& table : inputs) output_level = std::max(output_level, table.level);
    }
    if (inputs.empty()) return Status::Ok();

    // Snapshot only the readers referenced by this plan rather than copying the
    // complete file-number -> reader map on every compaction.
    std::vector<std::shared_ptr<SSTableReader>> input_readers;
    input_readers.reserve(inputs.size());
    {
        std::shared_lock lock(state_mutex_);
        for (const auto& table : inputs) {
            std::shared_ptr<SSTableReader> reader;
            Status reader_status = table_cache_->Get(TablePath(table.file_number),
                                                      table.file_number, &reader);
            if (!reader_status.ok()) {
                return reader_status;
            }
            input_readers.push_back(std::move(reader));
        }
    }

    std::vector<std::unique_ptr<InternalIterator>> children;
    std::vector<std::uint64_t> old_files;
    children.reserve(inputs.size());
    old_files.reserve(inputs.size());
    for (std::size_t index = 0; index < inputs.size(); ++index) {
        auto iterator = std::make_unique<SSTableIterator>(input_readers[index]);
        if (!iterator->status().ok()) return iterator->status();
        children.push_back(std::move(iterator));
        old_files.push_back(inputs[index].file_number);
    }

    VersionedMergingIterator merged(std::move(children));
    if (!merged.status().ok()) return merged.status();
    const auto oldest_snapshot = snapshot_registry_->Oldest();
    const SSTableOptions output_options{options_.sstable_block_bytes,
                                        options_.sstable_restart_interval,
                                        options_.bloom_bits_per_key,
                                        options_.sstable_compression,
                                        options_.sstable_zstd_level};

    struct OutputFile {
        SSTableMeta meta;
        std::shared_ptr<SSTableReader> reader;
    };
    std::vector<OutputFile> outputs;
    std::unique_ptr<SSTableBuilder> output_builder;
    std::vector<std::string> output_bloom_keys;
    std::uint64_t current_output_file = 0U;

    auto start_output = [&]() -> Status {
        current_output_file = ReserveFileNumber();
        output_bloom_keys.clear();
        return SSTableBuilder::Create(TablePath(current_output_file),
                                      current_output_file, output_options,
                                      &output_builder);
    };
    auto finish_output = [&]() -> Status {
        if (!output_builder) return Status::Ok();
        SSTableMeta meta;
        Status status = output_builder->Finish(&meta);
        if (!status.ok()) return status;
        status = WriteBloomFileAtomic(meta.path + ".bloom", output_bloom_keys,
                                      options_.bloom_bits_per_key);
        if (!status.ok()) return status;
        std::shared_ptr<SSTableReader> reader;
        status = SSTableReader::Open(meta.path, current_output_file, &reader,
                                     block_cache_);
        if (!status.ok()) return status;
        outputs.push_back(OutputFile{std::move(meta), std::move(reader)});
        output_builder.reset();
        output_bloom_keys.clear();
        current_output_file = 0U;
        return Status::Ok();
    };
    auto emit = [&](const std::string& key, const MemEntry& entry) -> Status {
        if (!output_builder) {
            Status status = start_output();
            if (!status.ok()) return status;
        }
        if (!output_bloom_keys.empty() && output_bloom_keys.back() != key &&
            output_builder->estimated_size() >= options_.compaction_output_file_bytes) {
            Status status = finish_output();
            if (!status.ok()) return status;
            status = start_output();
            if (!status.ok()) return status;
        }
        if (output_bloom_keys.empty() || output_bloom_keys.back() != key) {
            output_bloom_keys.push_back(key);
        }
        return output_builder->Add(key, entry);
    };

    while (merged.Valid()) {
        const std::string key(merged.key());
        std::vector<MemEntry> versions;
        while (merged.Valid() && merged.key() == key) {
            if (versions.empty() || versions.back().sequence != merged.entry().sequence) {
                versions.push_back(merged.entry());
            }
            merged.Next();
            if (!merged.status().ok()) return merged.status();
        }
        if (versions.empty()) continue;
        if (!oldest_snapshot.has_value()) {
            if (!versions.front().tombstone || !bottommost) {
                Status status = emit(key, versions.front());
                if (!status.ok()) return status;
            }
            continue;
        }
        bool kept_boundary = false;
        for (const auto& version : versions) {
            if (version.sequence > *oldest_snapshot) {
                Status status = emit(key, version);
                if (!status.ok()) return status;
            } else if (!kept_boundary) {
                Status status = emit(key, version);
                if (!status.ok()) return status;
                kept_boundary = true;
            }
        }
    }
    Status status = finish_output();
    if (!status.ok()) return status;

    // Rebase the compaction delta on the latest Version under the manifest
    // commit mutex. A concurrent flush may have added a new L0 table while the
    // merge was running; that table must survive this compaction commit.
    std::lock_guard manifest_lock(manifest_commit_mutex_);
    std::shared_ptr<const Version> latest_version;
    std::uint64_t manifest_next_file = 0U;
    std::uint64_t latest_persisted = 0U;
    {
        std::shared_lock lock(state_mutex_);
        latest_version = version_set_.current();
        manifest_next_file = next_file_number_;
        latest_persisted = persisted_sequence_;
    }
    auto selected = [&old_files](std::uint64_t number) {
        return std::find(old_files.begin(), old_files.end(), number) != old_files.end();
    };
    for (const auto number : old_files) {
        const auto found = std::find_if(
            latest_version->tables().begin(), latest_version->tables().end(),
            [number](const TableDescriptor& table) { return table.file_number == number; });
        if (found == latest_version->tables().end()) {
            return Status::Busy("Compaction input changed before manifest commit");
        }
    }
    std::vector<TableDescriptor> next_tables;
    next_tables.reserve(latest_version->size() - inputs.size() + outputs.size());
    for (const auto& table : latest_version->tables()) {
        if (!selected(table.file_number)) next_tables.push_back(table);
    }
    for (const auto& output : outputs) {
        next_tables.push_back(VersionSet::FromSSTableMeta(output.meta, output_level));
    }

    Version next_version(next_tables);
    Status invariant = next_version.ValidateLeveledInvariant();
    if (!invariant.ok()) return invariant;
    ManifestState new_manifest = VersionSet::ToManifestState(
        next_version, manifest_next_file, latest_persisted);
    MaybeCrashAt("before_compaction_manifest");
    status = FaultInjector::Instance().Check("before_compaction_manifest");
    if (!status.ok()) return status;
    status = Manifest::Save(directory_, new_manifest);
    if (!status.ok()) return status;
    {
        std::unique_lock lock(state_mutex_);
        for (const auto number : old_files) table_cache_->Erase(number);
        for (auto& output : outputs) {
            table_cache_->Insert(std::move(output.reader));
        }
        version_set_.Install(next_version.tables());
        manifest_state_ = std::move(new_manifest);
    }
    compaction_count_.fetch_add(1U, std::memory_order_relaxed);
    stat_background_compaction_count_.fetch_add(1U, std::memory_order_relaxed);
    for (const auto file_number : old_files) {
        block_cache_->EraseFile(file_number);
        std::error_code error;
        const std::string table_path = TablePath(file_number);
        fs::remove(table_path, error);
        error.clear();
        fs::remove(table_path + ".bloom", error);
    }
    (void)SyncDirectory(directory_);

    if (plan.has_value()) {
        std::shared_ptr<const Version> installed;
        {
            std::shared_lock lock(state_mutex_);
            installed = version_set_.current();
        }
        if (picker.Pick(*installed).has_value()) RequestCompaction();
    }
    return Status::Ok();
}

Status DB::WaitForFlushDrain() {
    std::unique_lock lock(background_mutex_);
    background_idle_cv_.wait(lock, [this] {
        if (!background_error_.ok()) {
            return true;
        }
        if (background_flush_requested_ || background_flush_running_) {
            return false;
        }
        std::shared_lock state_lock(state_mutex_);
        return immutable_memtable_ == nullptr;
    });
    return background_error_;
}

Status DB::WaitForCompactionDrain() {
    std::unique_lock lock(background_mutex_);
    background_idle_cv_.wait(lock, [this] {
        return !background_error_.ok() ||
               (!background_compaction_requested_ && !background_compaction_running_);
    });
    return background_error_;
}

Status DB::Flush() {
    {
        std::unique_lock write_lock(write_mutex_);
        if (closed_) {
            return Status::Shutdown("DB is closed");
        }
        Status status = background_status();
        if (!status.ok()) {
            return status;
        }

        // 如果已有 immutable，先等它完成，保证本次调用随后能冻结当前 active。
        bool has_immutable = false;
        {
            std::shared_lock state_lock(state_mutex_);
            has_immutable = immutable_memtable_ != nullptr;
        }
        if (has_immutable) {
            RequestFlush();
            const auto stall_begin = std::chrono::steady_clock::now();
            stat_write_stall_count_.fetch_add(1U, std::memory_order_relaxed);
            std::unique_lock background_lock(background_mutex_);
            background_idle_cv_.wait(background_lock, [this] {
                if (!background_error_.ok()) {
                    return true;
                }
                std::shared_lock state_lock(state_mutex_);
                return immutable_memtable_ == nullptr;
            });
            stat_write_stall_micros_.fetch_add(
                static_cast<std::uint64_t>(
                    std::chrono::duration_cast<std::chrono::microseconds>(
                        std::chrono::steady_clock::now() - stall_begin)
                        .count()),
                std::memory_order_relaxed);
            if (!background_error_.ok()) {
                return background_error_;
            }
        }
        status = RotateMemTableLocked();
        if (!status.ok() && status.code() != StatusCode::kBusy) {
            return status;
        }
    }
    return WaitForFlushDrain();
}

Status DB::Compact() {
    Status status = Flush();
    if (!status.ok()) {
        return status;
    }
    RequestCompaction();
    return WaitForCompactionDrain();
}

Status DB::Close() {
    std::lock_guard close_lock(close_mutex_);
    {
        std::unique_lock queue_lock(writer_queue_mutex_);
        if (!accepting_writes_ && closed_) {
            return Status::Ok();
        }
        accepting_writes_ = false;
        writer_queue_drained_cv_.wait(queue_lock, [this] {
            return writer_queue_.empty() && !writer_leader_active_;
        });
    }

    // Gracefully drain all writers admitted before Close(), then flush data
    // that still resides in mutable/immutable MemTables. A drain failure is
    // returned after background workers are stopped and resources are released.
    Status drain_status = Flush();
    if (drain_status.ok()) {
        drain_status = WaitForCompactionDrain();
    }

    {
        std::lock_guard lock(background_mutex_);
        background_stop_ = true;
    }
    background_cv_.notify_all();
    background_idle_cv_.notify_all();
    if (flush_background_thread_.joinable()) {
        flush_background_thread_.join();
    }
    if (compaction_background_thread_.joinable()) {
        compaction_background_thread_.join();
    }

    table_cache_->Clear();

    std::lock_guard write_lock(write_mutex_);
    if (closed_) {
        return drain_status;
    }
    closed_ = true;
    Status wal_status = wal_.Close();
    Status lock_status = lock_.Release();
    if (!drain_status.ok()) {
        return drain_status;
    }
    if (!wal_status.ok()) {
        return wal_status;
    }
    return lock_status;
}

std::uint64_t DB::last_sequence() const noexcept {
    std::lock_guard lock(write_mutex_);
    return last_sequence_;
}


}  // namespace minikv
