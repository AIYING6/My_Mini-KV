#include "minikv/compaction_picker.h"

#include <algorithm>
#include <limits>

namespace minikv {

bool CompactionPicker::Overlaps(const TableDescriptor& table, std::string_view lower,
                                std::string_view upper) {
    return !(table.largest_key < lower || table.smallest_key > upper);
}

double CompactionPicker::Score(const Version& version, std::uint32_t level) const {
    if (level == 0U) {
        const auto trigger = std::max<std::size_t>(1U, options_.l0_file_trigger);
        return static_cast<double>(version.LevelFileCount(0U)) /
               static_cast<double>(trigger);
    }

    std::uint64_t target = options_.level1_target_bytes;
    for (std::uint32_t current = 1U; current < level; ++current) {
        target *= std::max<std::uint64_t>(2U, options_.level_multiplier);
    }
    if (target == 0U) {
        return 0.0;
    }
    return static_cast<double>(version.LevelBytes(level)) /
           static_cast<double>(target);
}

std::optional<CompactionPlan> CompactionPicker::Pick(const Version& version) const {
    if (options_.max_levels < 2U) {
        return std::nullopt;
    }

    double best_score = 1.0;
    std::uint32_t source_level = options_.max_levels;
    for (std::uint32_t level = 0U; level + 1U < options_.max_levels; ++level) {
        const double score = Score(version, level);
        if (score > best_score ||
            (score >= 1.0 && source_level == options_.max_levels)) {
            best_score = score;
            source_level = level;
        }
    }
    if (source_level == options_.max_levels) {
        return std::nullopt;
    }

    auto source_files = version.LevelFiles(source_level);
    if (source_files.empty()) {
        return std::nullopt;
    }
    std::sort(source_files.begin(), source_files.end(),
              [](const auto& left, const auto& right) {
                  return left.file_number < right.file_number;
              });

    CompactionPlan plan;
    plan.source_level = source_level;
    plan.target_level = source_level + 1U;
    plan.score = best_score;

    const auto target_files = version.LevelFiles(plan.target_level);
    const auto overlap_bytes = [&](const TableDescriptor& candidate) {
        std::uint64_t bytes = 0U;
        for (const auto& target : target_files) {
            if (Overlaps(target, candidate.smallest_key, candidate.largest_key)) {
                bytes += target.file_size;
            }
        }
        return bytes;
    };

    const auto chosen = std::min_element(
        source_files.begin(), source_files.end(),
        [&](const auto& left, const auto& right) {
            const auto left_bytes = overlap_bytes(left);
            const auto right_bytes = overlap_bytes(right);
            if (left_bytes != right_bytes) {
                return left_bytes < right_bytes;
            }
            return left.file_number < right.file_number;
        });

    plan.source_inputs.push_back(*chosen);
    plan.smallest_key = chosen->smallest_key;
    plan.largest_key = chosen->largest_key;

    if (source_level == 0U) {
        bool changed = true;
        while (changed) {
            changed = false;
            for (const auto& table : source_files) {
                const bool already_selected = std::any_of(
                    plan.source_inputs.begin(), plan.source_inputs.end(),
                    [&](const auto& selected) {
                        return selected.file_number == table.file_number;
                    });
                if (already_selected ||
                    !Overlaps(table, plan.smallest_key, plan.largest_key)) {
                    continue;
                }

                plan.source_inputs.push_back(table);
                plan.smallest_key = std::min(plan.smallest_key, table.smallest_key);
                plan.largest_key = std::max(plan.largest_key, table.largest_key);
                changed = true;
            }
        }
    }

    for (const auto& table : target_files) {
        if (Overlaps(table, plan.smallest_key, plan.largest_key)) {
            plan.target_inputs.push_back(table);
        }
    }
    for (const auto& table : plan.target_inputs) {
        plan.smallest_key = std::min(plan.smallest_key, table.smallest_key);
        plan.largest_key = std::max(plan.largest_key, table.largest_key);
    }

    plan.bottommost_for_range = true;
    for (std::uint32_t level = plan.target_level + 1U;
         level < options_.max_levels; ++level) {
        for (const auto& table : version.LevelFiles(level)) {
            if (Overlaps(table, plan.smallest_key, plan.largest_key)) {
                plan.bottommost_for_range = false;
                return plan;
            }
        }
    }
    return plan;
}

}  // namespace minikv
