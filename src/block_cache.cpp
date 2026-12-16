#include "minikv/block_cache.h"

#include <algorithm>
#include <functional>
#include <stdexcept>

namespace minikv {

BlockCache::BlockCache(std::size_t capacity_bytes, std::size_t shard_count) {
    if (shard_count == 0U) {
        throw std::invalid_argument("block cache shard count must be > 0");
    }

    shards_.reserve(shard_count);
    const std::size_t base_capacity = capacity_bytes / shard_count;
    const std::size_t remainder = capacity_bytes % shard_count;
    for (std::size_t i = 0; i < shard_count; ++i) {
        const std::size_t capacity = base_capacity + (i < remainder ? 1U : 0U);
        shards_.push_back(std::make_unique<Shard>(capacity));
    }
}

std::size_t BlockCache::Hash::operator()(const BlockCacheKey& key) const noexcept {
    const auto a = std::hash<std::uint64_t>{}(key.file_number);
    const auto b = std::hash<std::uint64_t>{}(key.block_offset);
    return a ^ (b + 0x9e3779b97f4a7c15ULL + (a << 6U) + (a >> 2U));
}

BlockCache::Shard& BlockCache::shardFor(const BlockCacheKey& key) noexcept {
    return *shards_[hash_(key) % shards_.size()];
}

const BlockCache::Shard& BlockCache::shardFor(const BlockCacheKey& key) const noexcept {
    return *shards_[hash_(key) % shards_.size()];
}

bool BlockCache::Get(const BlockCacheKey& key, std::string* value) {
    if (value == nullptr) {
        return false;
    }

    Shard& shard = shardFor(key);
    std::lock_guard lock(shard.mutex);
    const auto iterator = shard.index.find(key);
    if (iterator == shard.index.end()) {
        ++shard.misses;
        return false;
    }

    shard.lru.splice(shard.lru.begin(), shard.lru, iterator->second);
    *value = iterator->second->value;
    ++shard.hits;
    return true;
}

void BlockCache::Put(const BlockCacheKey& key, std::string value) {
    if (value.empty()) {
        return;
    }

    Shard& shard = shardFor(key);
    if (shard.capacity_bytes == 0U || value.size() > shard.capacity_bytes) {
        return;
    }

    std::lock_guard lock(shard.mutex);
    const auto iterator = shard.index.find(key);
    if (iterator != shard.index.end()) {
        shard.bytes -= iterator->second->value.size();
        iterator->second->value = std::move(value);
        shard.bytes += iterator->second->value.size();
        shard.lru.splice(shard.lru.begin(), shard.lru, iterator->second);
        EvictLocked(shard);
        return;
    }

    shard.lru.push_front({key, std::move(value)});
    shard.index[key] = shard.lru.begin();
    shard.bytes += shard.lru.front().value.size();
    EvictLocked(shard);
}

void BlockCache::EvictLocked(Shard& shard) {
    while (shard.bytes > shard.capacity_bytes && !shard.lru.empty()) {
        auto iterator = std::prev(shard.lru.end());
        shard.bytes -= iterator->value.size();
        shard.index.erase(iterator->key);
        shard.lru.erase(iterator);
        ++shard.evictions;
    }
}

void BlockCache::EraseFile(std::uint64_t file_number) {
    for (auto& shard_ptr : shards_) {
        Shard& shard = *shard_ptr;
        std::lock_guard lock(shard.mutex);
        for (auto iterator = shard.lru.begin(); iterator != shard.lru.end();) {
            if (iterator->key.file_number == file_number) {
                shard.bytes -= iterator->value.size();
                shard.index.erase(iterator->key);
                iterator = shard.lru.erase(iterator);
            } else {
                ++iterator;
            }
        }
    }
}

BlockCacheStats BlockCache::stats() const {
    BlockCacheStats total;
    for (const auto& shard_ptr : shards_) {
        const Shard& shard = *shard_ptr;
        std::lock_guard lock(shard.mutex);
        total.hits += shard.hits;
        total.misses += shard.misses;
        total.evictions += shard.evictions;
        total.bytes += shard.bytes;
        total.entries += shard.index.size();
    }
    return total;
}

}  // namespace minikv
