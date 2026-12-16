#include "minikv/memtable.h"

#include <mutex>
#include <utility>

namespace minikv {

void MemTable::Put(std::string key, std::string value,
                   std::uint64_t sequence) {
    std::unique_lock lock(mutex_);
    approximate_memory_usage_ += key.size() + value.size() + sizeof(MemEntry);
    table_.Put(std::move(key), MemEntry{sequence, false, std::move(value)});
}

void MemTable::Delete(std::string key, std::uint64_t sequence) {
    std::unique_lock lock(mutex_);
    approximate_memory_usage_ += key.size() + sizeof(MemEntry);
    table_.Put(std::move(key), MemEntry{sequence, true, {}});
}

GetResult MemTable::Get(std::string_view key,
                        std::uint64_t snapshot_sequence) const {
    std::shared_lock lock(mutex_);
    const MemEntry* entry = table_.Get(key, snapshot_sequence);
    if (entry == nullptr) {
        return {};
    }
    return GetResult{true, entry->tombstone, entry->sequence, entry->value};
}

std::vector<std::pair<std::string, MemEntry>> MemTable::Scan(
    std::string_view begin, std::string_view end,
    std::uint64_t snapshot_sequence, std::size_t limit) const {
    std::shared_lock lock(mutex_);
    return table_.Scan(begin, end, snapshot_sequence, limit);
}

std::vector<std::pair<std::string, MemEntry>> MemTable::All() const {
    std::shared_lock lock(mutex_);
    return table_.All();
}

std::vector<std::pair<std::string, MemEntry>> MemTable::AllVersions() const {
    std::shared_lock lock(mutex_);
    return table_.AllVersions();
}

std::size_t MemTable::size() const {
    std::shared_lock lock(mutex_);
    return table_.size();
}

std::size_t MemTable::version_count() const {
    std::shared_lock lock(mutex_);
    return table_.version_count();
}

std::size_t MemTable::approximate_memory_usage() const {
    std::shared_lock lock(mutex_);
    return approximate_memory_usage_;
}

}  // namespace minikv
