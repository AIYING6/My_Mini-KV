#pragma once

#include <cstdint>
#include <functional>
#include <string>

#include "minikv/status.h"
#include "minikv/write_batch.h"

namespace minikv {

enum class SyncMode {
    kAlways,
    kNever,
};

struct WalRecord {
    std::uint64_t first_sequence{0U};
    WriteBatch batch;
};

class WalWriter final {
  public:
    WalWriter() = default;
    ~WalWriter();

    WalWriter(const WalWriter&) = delete;
    WalWriter& operator=(const WalWriter&) = delete;

    Status Open(const std::string& path);
    Status Append(std::uint64_t first_sequence, const WriteBatch& batch,
                  SyncMode sync_mode);
    Status Sync();
    Status Reset();
    Status Close();

    [[nodiscard]] bool is_open() const noexcept { return fd_ >= 0; }
    [[nodiscard]] const std::string& path() const noexcept { return path_; }
    // Bytes currently in the WAL file, tracked in memory so callers can make
    // rotation decisions without a stat() per append. Seeded from the file
    // size at Open() time so re-opening an existing segment is accurate.
    [[nodiscard]] std::uint64_t bytes_written() const noexcept { return bytes_written_; }

  private:
    int fd_{-1};
    std::string path_;
    std::uint64_t bytes_written_{0U};
};

using WalRecordCallback = std::function<Status(const WalRecord&)>;

// ReplayWal never mutates the WAL. On successful replay, this describes the
// boundary of the last fully validated record and whether EOF cut a record.
struct WalReplayInfo {
    std::uint64_t valid_bytes{0U};
    bool truncated_tail{false};
};

/**
 * Sequentially replays WAL records.
 *
 * A partial final header/payload is treated as a crash tail and ignored.
 * A complete record with invalid magic/version/checksum is corruption.
 */
Status ReplayWal(const std::string& path, const WalRecordCallback& callback,
                 std::uint64_t* max_sequence = nullptr,
                 WalReplayInfo* replay_info = nullptr);

}  // namespace minikv
