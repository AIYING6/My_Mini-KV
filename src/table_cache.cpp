#include "minikv/table_cache.h"

#include <stdexcept>
#include <utility>

namespace minikv {

TableCache::TableCache(std::size_t capacity, std::shared_ptr<BlockCache> block_cache)
    : capacity_(capacity), block_cache_(std::move(block_cache)) {
    if (capacity_ == 0U) {
        throw std::invalid_argument("TableCache capacity must be positive");
    }
}

Status TableCache::Get(const std::string& path, std::uint64_t file_number,
                       std::shared_ptr<SSTableReader>* reader) {
    if (reader == nullptr) {
        return Status::InvalidArgument("TableCache reader output must not be null");
    }
    {
        std::lock_guard lock(mutex_);
        const auto found = entries_.find(file_number);
        if (found != entries_.end()) {
            touchLocked(found);
            *reader = found->second.reader;
            return Status::Ok();
        }
    }

    // Open outside the cache mutex: disk I/O must not serialize unrelated cache
    // hits. A concurrent miss may open the same file too; the loser simply
    // discards its temporary reader after the second lookup below.
    std::shared_ptr<SSTableReader> opened;
    Status status = SSTableReader::Open(path, file_number, &opened, block_cache_);
    if (!status.ok()) {
        return status;
    }

    std::lock_guard lock(mutex_);
    const auto existing = entries_.find(file_number);
    if (existing != entries_.end()) {
        touchLocked(existing);
        *reader = existing->second.reader;
        return Status::Ok();
    }
    lru_.push_front(file_number);
    entries_.emplace(file_number, Entry{opened, lru_.begin()});
    evictLocked();
    *reader = std::move(opened);
    return Status::Ok();
}

void TableCache::Insert(std::shared_ptr<SSTableReader> reader) {
    if (!reader) return;
    const std::uint64_t file_number = reader->meta().file_number;
    std::lock_guard lock(mutex_);
    const auto found = entries_.find(file_number);
    if (found != entries_.end()) {
        found->second.reader = std::move(reader);
        touchLocked(found);
        return;
    }
    lru_.push_front(file_number);
    entries_.emplace(file_number, Entry{std::move(reader), lru_.begin()});
    evictLocked();
}

void TableCache::Erase(std::uint64_t file_number) {
    std::lock_guard lock(mutex_);
    const auto found = entries_.find(file_number);
    if (found == entries_.end()) return;
    lru_.erase(found->second.lru_position);
    entries_.erase(found);
}

void TableCache::Clear() {
    std::lock_guard lock(mutex_);
    entries_.clear();
    lru_.clear();
}

std::size_t TableCache::size() const {
    std::lock_guard lock(mutex_);
    return entries_.size();
}

void TableCache::touchLocked(
    std::unordered_map<std::uint64_t, Entry>::iterator iterator) {
    lru_.erase(iterator->second.lru_position);
    lru_.push_front(iterator->first);
    iterator->second.lru_position = lru_.begin();
}

void TableCache::evictLocked() {
    while (entries_.size() > capacity_) {
        const std::uint64_t victim = lru_.back();
        lru_.pop_back();
        entries_.erase(victim);
    }
}

}  // namespace minikv
