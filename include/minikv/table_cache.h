#pragma once

#include <cstddef>
#include <cstdint>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

#include "minikv/block_cache.h"
#include "minikv/sstable.h"
#include "minikv/status.h"

namespace minikv {

/**
 * Bounded LRU cache of open SSTable readers.
 *
 * Version metadata may reference arbitrarily many live SSTables, but keeping a
 * reader (and therefore an fd) open for every file makes fd usage O(N tables).
 * TableCache bounds the steady-state open-reader set while active operations
 * retain shared_ptr snapshots safely across eviction.
 */
class TableCache final {
  public:
    TableCache(std::size_t capacity, std::shared_ptr<BlockCache> block_cache);

    Status Get(const std::string& path, std::uint64_t file_number,
               std::shared_ptr<SSTableReader>* reader);
    void Insert(std::shared_ptr<SSTableReader> reader);
    void Erase(std::uint64_t file_number);
    void Clear();

    [[nodiscard]] std::size_t size() const;
    [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }

  private:
    struct Entry {
        std::shared_ptr<SSTableReader> reader;
        std::list<std::uint64_t>::iterator lru_position;
    };

    void touchLocked(std::unordered_map<std::uint64_t, Entry>::iterator iterator);
    void evictLocked();

    const std::size_t capacity_;
    std::shared_ptr<BlockCache> block_cache_;
    mutable std::mutex mutex_;
    std::list<std::uint64_t> lru_;
    std::unordered_map<std::uint64_t, Entry> entries_;
};

}  // namespace minikv
