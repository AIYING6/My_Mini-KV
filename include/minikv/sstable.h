#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "minikv/block_cache.h"
#include "minikv/memtable.h"
#include "minikv/status.h"

namespace minikv {

enum class CompressionType : std::uint32_t {
    kNone = 0U,
    kZstd = 1U,
};

struct SSTableOptions {
    std::size_t block_size{4U * 1024U};
    std::size_t restart_interval{16U};
    std::size_t bloom_bits_per_key{10U};
    CompressionType compression{CompressionType::kNone};
    int zstd_level{3};
};

Status ValidateSSTableOptions(const SSTableOptions& options);

struct SSTableMeta {
    std::uint64_t file_number{0U};
    std::string path;
    std::uint64_t file_size{0U};
    std::uint64_t entry_count{0U};
    std::uint64_t smallest_sequence{0U};
    std::uint64_t largest_sequence{0U};
    std::string smallest_key;
    std::string largest_key;
    std::size_t data_block_count{0U};
};

/**
 * Data-block builder used by SSTableWriter.
 * Entries must arrive in strictly increasing user-key order.
 */
class DataBlockBuilder final {
  public:
    explicit DataBlockBuilder(std::size_t restart_interval);

    Status Add(std::string_view key, const MemEntry& entry);
    [[nodiscard]] std::string Finish() const;
    [[nodiscard]] std::size_t EstimatedSize() const noexcept;
    [[nodiscard]] std::size_t entry_count() const noexcept { return entry_count_; }
    [[nodiscard]] std::size_t restart_count() const noexcept {
        return restart_offsets_.size();
    }
    [[nodiscard]] bool empty() const noexcept { return entry_count_ == 0U; }
    [[nodiscard]] const std::string& last_key() const noexcept { return last_key_; }
    [[nodiscard]] std::uint64_t last_sequence() const noexcept { return last_sequence_; }

  private:
    std::size_t restart_interval_{16U};
    std::size_t entries_since_restart_{0U};
    std::size_t entry_count_{0U};
    std::string payload_;
    std::string last_key_;
    std::uint64_t last_sequence_{0U};
    std::vector<std::uint32_t> restart_offsets_;
};

Status DecodeDataBlock(
    std::string_view payload,
    std::vector<std::pair<std::string, MemEntry>>* entries,
    std::vector<std::uint32_t>* restart_offsets = nullptr);

class SSTableReader final {
  public:
    static Status Open(const std::string& path, std::uint64_t file_number,
                       std::shared_ptr<SSTableReader>* reader,
                       std::shared_ptr<BlockCache> block_cache = nullptr);
    ~SSTableReader();

    SSTableReader(const SSTableReader&) = delete;
    SSTableReader& operator=(const SSTableReader&) = delete;

    [[nodiscard]] GetResult Get(std::string_view key, Status* status) const;
    [[nodiscard]] GetResult Get(std::string_view key,
                                std::uint64_t snapshot_sequence,
                                Status* status) const;
    Status Scan(std::string_view begin, std::string_view end,
                std::vector<std::pair<std::string, MemEntry>>* entries) const;
    [[nodiscard]] const SSTableMeta& meta() const noexcept { return meta_; }
    [[nodiscard]] std::size_t block_count() const noexcept { return index_.size(); }
    Status ReadBlockByIndex(std::size_t block_index,
                            std::vector<std::pair<std::string, MemEntry>>* entries) const;
    [[nodiscard]] std::size_t FindBlockForKey(std::string_view key) const;

  private:
    struct IndexEntry {
        std::string last_key;
        std::uint64_t offset{0U};
        std::uint32_t payload_size{0U};
        std::uint32_t uncompressed_size{0U};
        CompressionType compression{CompressionType::kNone};
    };

    SSTableReader(int fd, SSTableMeta meta,
                  std::vector<IndexEntry> index, std::string bloom_filter,
                  std::shared_ptr<BlockCache> block_cache);

    // Loads the raw (already decompressed) payload of a block, going through
    // the block cache. Does not decode entries.
    Status LoadBlockPayload(const IndexEntry& index_entry, std::string* payload) const;
    Status ReadBlock(const IndexEntry& index_entry,
                     std::vector<std::pair<std::string, MemEntry>>* entries) const;

    // Point lookup on a raw payload: binary-searches the restart array to the
    // restart interval that can contain `key`, then decodes only that interval.
    // Falls back to a full decode when the payload does not carry restarts
    // (legacy or malformed) so correctness never depends on this fast path.
    GetResult GetInBlock(const std::string& payload, std::string_view key,
                         std::uint64_t snapshot_sequence, Status* status) const;

    int fd_{-1};
    SSTableMeta meta_;
    std::vector<IndexEntry> index_;
    std::string bloom_filter_;
    std::shared_ptr<BlockCache> block_cache_;
};


/**
 * Incremental SSTable writer. Records are added in internal-key order
 * (user_key ASC, sequence DESC) and data blocks are flushed as they fill.
 * This lets compaction stream merged records directly to disk instead of
 * materializing the complete output value set in memory first.
 */
class SSTableBuilder final {
  public:
    static Status Create(const std::string& final_path, std::uint64_t file_number,
                         const SSTableOptions& options,
                         std::unique_ptr<SSTableBuilder>* builder);
    ~SSTableBuilder();

    SSTableBuilder(const SSTableBuilder&) = delete;
    SSTableBuilder& operator=(const SSTableBuilder&) = delete;

    Status Add(std::string_view key, const MemEntry& entry);
    Status Finish(SSTableMeta* meta);
    [[nodiscard]] std::uint64_t entry_count() const noexcept { return entry_count_; }
    [[nodiscard]] std::uint64_t estimated_size() const noexcept {
        return offset_ + static_cast<std::uint64_t>(block_.EstimatedSize());
    }

  private:
    struct IndexEntry {
        std::string last_key;
        std::uint64_t offset{0U};
        std::uint32_t payload_size{0U};
        std::uint32_t uncompressed_size{0U};
        CompressionType compression{CompressionType::kNone};
    };

    SSTableBuilder(std::string final_path, std::string temp_path,
                   std::uint64_t file_number, SSTableOptions options, int fd,
                   std::uint64_t offset);
    Status FlushBlock();

    std::string final_path_;
    std::string temp_path_;
    std::uint64_t file_number_{0U};
    SSTableOptions options_;
    int fd_{-1};
    std::uint64_t offset_{0U};
    std::uint64_t entry_count_{0U};
    std::uint64_t smallest_sequence_{0U};
    std::uint64_t largest_sequence_{0U};
    std::string smallest_key_;
    std::string largest_key_;
    std::string last_key_;
    std::uint64_t last_sequence_{0U};
    DataBlockBuilder block_;
    std::vector<IndexEntry> index_;
    bool finished_{false};
};

/**
 * Writes an immutable SSTable through a temporary file, fdatasync, rename,
 * then fsync(parent directory). accepts internal records ordered by
 * (user_key ASC, sequence DESC), so one user key may persist multiple versions.
 */
Status BuildSSTableAtomic(
    const std::string& final_path, std::uint64_t file_number,
    const std::vector<std::pair<std::string, MemEntry>>& entries,
    const SSTableOptions& options, SSTableMeta* meta);

}  // namespace minikv
