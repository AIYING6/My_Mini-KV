#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "minikv/arena.h"

namespace minikv {

struct MemEntry {
    std::uint64_t sequence{0U};
    bool tombstone{false};
    std::string value;
};

class SkipList final {
  public:
    static constexpr int kMaxHeight = 16;

    SkipList();
    ~SkipList();
    SkipList(const SkipList&) = delete;
    SkipList& operator=(const SkipList&) = delete;

    void Put(std::string key, MemEntry entry);

    [[nodiscard]] const MemEntry* Get(std::string_view key) const {
        return Get(key, std::numeric_limits<std::uint64_t>::max());
    }
    [[nodiscard]] const MemEntry* Get(std::string_view key,
                                      std::uint64_t snapshot_sequence) const;

    [[nodiscard]] std::vector<std::pair<std::string, MemEntry>> Scan(
        std::string_view begin, std::string_view end, std::size_t limit = 0U) const {
        return Scan(begin, end, std::numeric_limits<std::uint64_t>::max(), limit);
    }
    [[nodiscard]] std::vector<std::pair<std::string, MemEntry>> Scan(
        std::string_view begin, std::string_view end,
        std::uint64_t snapshot_sequence, std::size_t limit = 0U) const;

    [[nodiscard]] std::vector<std::pair<std::string, MemEntry>> AllVersions() const;
    [[nodiscard]] std::vector<std::pair<std::string, MemEntry>> All() const {
        return Scan("", "", std::numeric_limits<std::uint64_t>::max(), 0U);
    }

    [[nodiscard]] std::size_t size() const noexcept { return user_key_count_; }
    [[nodiscard]] std::size_t version_count() const noexcept { return version_count_; }
    [[nodiscard]] std::size_t arena_memory_usage() const noexcept {
        return arena_.memory_usage();
    }

  private:
    struct Node {
        Node(std::string key_value, MemEntry entry_value, Node** next_value,
             int height_value)
            : key(std::move(key_value)),
              entry(std::move(entry_value)),
              next(next_value),
              height(height_value) {}

        std::string key;
        MemEntry entry;
        Node** next;
        int height;
    };

    [[nodiscard]] Node* NewNode(std::string key, MemEntry entry, int height);
    [[nodiscard]] int RandomHeight();
    [[nodiscard]] Node* FindGreaterOrEqual(
        std::string_view key, std::uint64_t sequence,
        std::vector<Node*>* previous = nullptr) const;
    [[nodiscard]] static bool ComesBefore(const Node& node, std::string_view key,
                                          std::uint64_t sequence) noexcept;

    Arena arena_;
    Node* head_{nullptr};
    int height_{1};
    std::size_t user_key_count_{0U};
    std::size_t version_count_{0U};
    std::uint32_t random_state_{0x12345678U};
};

}  // namespace minikv
