#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "minikv/status.h"

namespace minikv {

struct ManifestTableMeta {
    std::uint64_t file_number{0U};
    std::uint32_t level{0U};
    std::uint64_t file_size{0U};
    std::uint64_t smallest_sequence{0U};
    std::uint64_t largest_sequence{0U};
    std::string smallest_key;
    std::string largest_key;
};

struct ManifestState {
    std::uint64_t next_file_number{1U};
    std::uint64_t last_sequence{0U};
    std::vector<ManifestTableMeta> tables;
};

/**
 * Persisted metadata snapshot.
 *
 * Format V2 在 的 file-number 列表基础上增加 level、key range、sequence range
 * 和 file size。Load 仍能读取 的 V1 Manifest，并把旧表视为 L0。
 */
class Manifest final {
  public:
    static Status LoadOrCreate(const std::string& directory,
                               ManifestState* state);
    static Status Save(const std::string& directory,
                       const ManifestState& state);

    [[nodiscard]] static std::string CurrentPath(const std::string& directory);
    [[nodiscard]] static std::string ManifestPath(const std::string& directory);
};

}  // namespace minikv
