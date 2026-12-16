#include "minikv/version_set.h"

#include <algorithm>
#include <utility>

namespace minikv {

Version::Version(std::vector<TableDescriptor> tables)
    : tables_(std::move(tables)) {
    std::sort(tables_.begin(), tables_.end(), [](const auto& lhs, const auto& rhs) {
        if (lhs.level != rhs.level) {
            return lhs.level < rhs.level;
        }
        if (lhs.level == 0U) {
            return lhs.file_number < rhs.file_number;
        }
        if (lhs.smallest_key != rhs.smallest_key) {
            return lhs.smallest_key < rhs.smallest_key;
        }
        return lhs.file_number < rhs.file_number;
    });

    std::uint32_t max_level = 0U;
    for (const auto& table : tables_) max_level = std::max(max_level, table.level);
    level_ranges_.assign(static_cast<std::size_t>(max_level) + 1U,
                         {tables_.size(), tables_.size()});
    std::size_t begin = 0U;
    while (begin < tables_.size()) {
        const std::uint32_t level = tables_[begin].level;
        std::size_t end = begin + 1U;
        while (end < tables_.size() && tables_[end].level == level) ++end;
        level_ranges_[level] = {begin, end};
        begin = end;
    }
}

std::vector<TableDescriptor> Version::LevelFiles(std::uint32_t level) const {
    std::vector<TableDescriptor> result;
    for (const auto& table : tables_) {
        if (table.level == level) {
            result.push_back(table);
        }
    }
    return result;
}


std::vector<const TableDescriptor*> Version::LookupCandidates(std::string_view key) const {
    std::vector<const TableDescriptor*> result;
    if (tables_.empty() || level_ranges_.empty()) return result;

    // L0 files may overlap, so every range hit remains a candidate.
    const auto [l0_begin, l0_end] = level_ranges_[0];
    if (l0_begin != tables_.size()) {
        for (std::size_t i = l0_begin; i < l0_end; ++i) {
            if (tables_[i].MayContain(key)) result.push_back(&tables_[i]);
        }
    }

    // L1+ ranges must not overlap. Files are sorted by smallest_key, so the
    // first file whose largest_key >= key is the only possible candidate.
    for (std::size_t level = 1U; level < level_ranges_.size(); ++level) {
        const auto [begin_index, end_index] = level_ranges_[level];
        if (begin_index == tables_.size()) continue;
        auto first = tables_.begin() + static_cast<std::ptrdiff_t>(begin_index);
        auto last = tables_.begin() + static_cast<std::ptrdiff_t>(end_index);
        const auto it = std::lower_bound(
            first, last, key,
            [](const TableDescriptor& table, std::string_view target) {
                return !table.largest_key.empty() && table.largest_key < target;
            });
        if (it != last && it->MayContain(key)) result.push_back(&*it);
    }
    return result;
}

std::size_t Version::LevelFileCount(std::uint32_t level) const {
    return static_cast<std::size_t>(
        std::count_if(tables_.begin(), tables_.end(),
                      [level](const auto& table) { return table.level == level; }));
}

std::uint64_t Version::LevelBytes(std::uint32_t level) const {
    std::uint64_t total = 0U;
    for (const auto& table : tables_) if (table.level == level) total += table.file_size;
    return total;
}

Status Version::ValidateLeveledInvariant() const {
    std::uint32_t max_level = 0U;
    for (const auto& table : tables_) max_level = std::max(max_level, table.level);
    for (std::uint32_t level = 1U; level <= max_level; ++level) {
        const auto files = LevelFiles(level);
        for (std::size_t i = 1U; i < files.size(); ++i) {
            if (!files[i-1U].largest_key.empty() && !files[i].smallest_key.empty() &&
                files[i-1U].largest_key >= files[i].smallest_key) {
                return Status::Corruption("Leveled invariant violated: L1+ ranges overlap");
            }
        }
    }
    return Status::Ok();
}

VersionSet::VersionSet()
    : current_(std::make_shared<Version>()) {}

void VersionSet::Install(std::vector<TableDescriptor> tables) {
    current_ = std::make_shared<Version>(std::move(tables));
}

TableDescriptor VersionSet::FromSSTableMeta(const SSTableMeta& meta,
                                             std::uint32_t level) {
    return TableDescriptor{meta.file_number,
                           level,
                           meta.file_size,
                           meta.smallest_sequence,
                           meta.largest_sequence,
                           meta.smallest_key,
                           meta.largest_key};
}

ManifestState VersionSet::ToManifestState(const Version& version,
                                           std::uint64_t next_file_number,
                                           std::uint64_t last_sequence) {
    ManifestState state;
    state.next_file_number = next_file_number;
    state.last_sequence = last_sequence;
    state.tables.reserve(version.tables().size());
    for (const auto& table : version.tables()) {
        state.tables.push_back(ManifestTableMeta{table.file_number,
                                                table.level,
                                                table.file_size,
                                                table.smallest_sequence,
                                                table.largest_sequence,
                                                table.smallest_key,
                                                table.largest_key});
    }
    return state;
}

}  // namespace minikv
