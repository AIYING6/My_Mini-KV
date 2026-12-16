#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include "minikv/status.h"
#include "minikv/wal.h"

namespace minikv {

struct WalSegmentInfo {
    std::uint64_t number{0U};
    std::string path;
    std::uint64_t bytes{0U};
    std::uint64_t min_sequence{0U};
    std::uint64_t max_sequence{0U};
};

class SegmentedWal final {
  public:
    SegmentedWal() = default;
    ~SegmentedWal();

    Status Open(const std::string& directory, std::size_t rotate_bytes);
    Status Append(std::uint64_t first_sequence, const WriteBatch& batch,
                  SyncMode mode);
    Status Sync();
    Status Close();
    Status Reclaim(std::uint64_t persisted_sequence);

    [[nodiscard]] std::uint64_t active_segment() const noexcept;
    [[nodiscard]] static Status Replay(
        const std::string& directory, std::uint64_t persisted_sequence,
        const WalRecordCallback& callback, std::uint64_t* max_sequence = nullptr);
    [[nodiscard]] static std::vector<WalSegmentInfo> List(
        const std::string& directory);

  private:
    Status Rotate();
    [[nodiscard]] std::string SegmentPath(std::uint64_t number) const;

    std::string directory_;
    std::size_t rotate_bytes_{4U * 1024U * 1024U};
    std::uint64_t active_segment_{0U};
    WalWriter writer_;
    mutable std::mutex mutex_;
};

struct CheckpointState {
    std::uint64_t persisted_sequence{0U};
    std::uint64_t next_file_number{1U};
    std::uint64_t next_wal_number{1U};
};

Status SaveCheckpointAtomic(const std::string& directory,
                            const CheckpointState& state);
Status LoadCheckpoint(const std::string& directory, CheckpointState* state);

}  // namespace minikv
