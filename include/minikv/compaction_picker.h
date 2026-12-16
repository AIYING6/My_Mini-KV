#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>
#include "minikv/version_set.h"
namespace minikv {
struct LeveledCompactionOptions {
  std::uint32_t max_levels{4U};
  std::size_t l0_file_trigger{4U};
  std::uint64_t level1_target_bytes{4ULL*1024ULL*1024ULL};
  std::uint64_t level_multiplier{10U};
};
struct CompactionPlan {
  std::uint32_t source_level{0U};
  std::uint32_t target_level{1U};
  double score{0.0};
  std::string smallest_key;
  std::string largest_key;
  std::vector<TableDescriptor> source_inputs;
  std::vector<TableDescriptor> target_inputs;
  bool bottommost_for_range{false};
};
class CompactionPicker final {
 public:
  explicit CompactionPicker(LeveledCompactionOptions options) : options_(options) {}
  [[nodiscard]] std::optional<CompactionPlan> Pick(const Version& version) const;
  [[nodiscard]] double Score(const Version& version, std::uint32_t level) const;
 private:
  [[nodiscard]] static bool Overlaps(const TableDescriptor& t, std::string_view lo, std::string_view hi);
  LeveledCompactionOptions options_;
};
}
