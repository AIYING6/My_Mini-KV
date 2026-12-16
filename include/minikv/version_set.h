#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "minikv/manifest.h"
#include "minikv/sstable.h"
#include "minikv/status.h"

namespace minikv {

struct TableDescriptor {
    std::uint64_t file_number{0U};
    std::uint32_t level{0U};
    std::uint64_t file_size{0U};
    std::uint64_t smallest_sequence{0U};
    std::uint64_t largest_sequence{0U};
    std::string smallest_key;
    std::string largest_key;

    [[nodiscard]] bool MayContain(std::string_view key) const noexcept {
        return (smallest_key.empty() || key >= smallest_key) &&
               (largest_key.empty() || key <= largest_key);
    }
};

/**
 * 一份不可变的“当前磁盘视图”。
 * L0 允许重叠；L1+ 满足非重叠不变量，可按 smallest_key 二分定位。
 */
class Version final {
  public:
    explicit Version(std::vector<TableDescriptor> tables = {});

    [[nodiscard]] const std::vector<TableDescriptor>& tables() const noexcept {
        return tables_;
    }
    [[nodiscard]] std::vector<TableDescriptor> LevelFiles(std::uint32_t level) const;
    /**
     * Return only SSTables that can contain key. L0 may overlap and therefore
     * can return multiple files; L1+ obey the non-overlap invariant and use a
     * binary search to return at most one file per level.
     */
    [[nodiscard]] std::vector<const TableDescriptor*> LookupCandidates(
        std::string_view key) const;
    [[nodiscard]] std::size_t LevelFileCount(std::uint32_t level) const;
    [[nodiscard]] std::uint64_t LevelBytes(std::uint32_t level) const;
    [[nodiscard]] Status ValidateLeveledInvariant() const;
    [[nodiscard]] std::size_t size() const noexcept { return tables_.size(); }

  private:
    std::vector<TableDescriptor> tables_;
    // Half-open [begin,end) ranges into tables_, indexed by level. Empty levels
    // have begin == end. Built once because Version is immutable.
    std::vector<std::pair<std::size_t, std::size_t>> level_ranges_;
};

class VersionSet final {
  public:
    VersionSet();

    [[nodiscard]] std::shared_ptr<const Version> current() const noexcept {
        return current_;
    }
    void Install(std::vector<TableDescriptor> tables);

    [[nodiscard]] static TableDescriptor FromSSTableMeta(const SSTableMeta& meta,
                                                         std::uint32_t level);
    [[nodiscard]] static ManifestState ToManifestState(
        const Version& version, std::uint64_t next_file_number,
        std::uint64_t last_sequence);

  private:
    std::shared_ptr<const Version> current_;
};

}  // namespace minikv
