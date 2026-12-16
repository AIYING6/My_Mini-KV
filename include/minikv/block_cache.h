#pragma once

#include <cstddef>
#include <cstdint>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace minikv {

struct BlockCacheKey {
    std::uint64_t file_number{0};
    std::uint64_t block_offset{0};
    bool operator==(const BlockCacheKey& other) const noexcept {
        return file_number == other.file_number && block_offset == other.block_offset;
    }
};

struct BlockCacheStats {
    std::uint64_t hits{0};
    std::uint64_t misses{0};
    std::uint64_t evictions{0};
    std::size_t bytes{0};
    std::size_t entries{0};
};

class BlockCache final {
  public:
    explicit BlockCache(std::size_t capacity_bytes, std::size_t shard_count = 1U);

    bool Get(const BlockCacheKey& key, std::string* value);
    void Put(const BlockCacheKey& key, std::string value);
    void EraseFile(std::uint64_t file_number);
    [[nodiscard]] BlockCacheStats stats() const;
    [[nodiscard]] std::size_t shard_count() const noexcept { return shards_.size(); }

  private:
    struct Hash {
        std::size_t operator()(const BlockCacheKey& key) const noexcept;
    };
    struct Entry {
        BlockCacheKey key;
        std::string value;
    };
    using List = std::list<Entry>;

    struct Shard {
        explicit Shard(std::size_t capacity) : capacity_bytes(capacity) {}

        std::size_t capacity_bytes{0U};
        mutable std::mutex mutex;
        List lru;
        std::unordered_map<BlockCacheKey, List::iterator, Hash> index;
        std::size_t bytes{0U};
        std::uint64_t hits{0U};
        std::uint64_t misses{0U};
        std::uint64_t evictions{0U};
    };

    [[nodiscard]] Shard& shardFor(const BlockCacheKey& key) noexcept;
    [[nodiscard]] const Shard& shardFor(const BlockCacheKey& key) const noexcept;
    static void EvictLocked(Shard& shard);

    Hash hash_;
    std::vector<std::unique_ptr<Shard>> shards_;
};

}  // namespace minikv
