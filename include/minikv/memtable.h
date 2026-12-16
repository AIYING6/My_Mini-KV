#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "minikv/skiplist.h"

namespace minikv {

struct GetResult {
    bool found{false};
    bool tombstone{false};
    std::uint64_t sequence{0U};
    std::string value;
};

/** 一个 MemTable 内允许同一 user key 保存多个 sequence 版本。 */
class MemTable final {
  public:
    void Put(std::string key, std::string value, std::uint64_t sequence);
    void Delete(std::string key, std::uint64_t sequence);

    [[nodiscard]] GetResult Get(std::string_view key) const {
        return Get(key, std::numeric_limits<std::uint64_t>::max());
    }
    [[nodiscard]] GetResult Get(std::string_view key,
                                std::uint64_t snapshot_sequence) const;

    [[nodiscard]] std::vector<std::pair<std::string, MemEntry>> Scan(
        std::string_view begin, std::string_view end,
        std::size_t limit = 0U) const {
        return Scan(begin, end, std::numeric_limits<std::uint64_t>::max(), limit);
    }
    [[nodiscard]] std::vector<std::pair<std::string, MemEntry>> Scan(
        std::string_view begin, std::string_view end,
        std::uint64_t snapshot_sequence, std::size_t limit = 0U) const;

    /** 当前最新视图，每个 user key 最多一个版本。 */
    [[nodiscard]] std::vector<std::pair<std::string, MemEntry>> All() const;
    /** Flush/Compaction 使用：保留全部内部版本。 */
    [[nodiscard]] std::vector<std::pair<std::string, MemEntry>> AllVersions() const;

    [[nodiscard]] std::size_t size() const;
    [[nodiscard]] std::size_t version_count() const;
    [[nodiscard]] std::size_t approximate_memory_usage() const;

  private:
    mutable std::shared_mutex mutex_;
    SkipList table_;
    std::size_t approximate_memory_usage_{0U};
};

}  // namespace minikv
