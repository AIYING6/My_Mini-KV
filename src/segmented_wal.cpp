#include "minikv/segmented_wal.h"

#include <algorithm>
#include <cerrno>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <regex>
#include <sstream>
#include <fcntl.h>
#include <unistd.h>

#include "minikv/coding.h"
#include "minikv/crc32c.h"
#include "minikv/file_io.h"

namespace minikv {
namespace fs = std::filesystem;
namespace {

std::string SegmentName(std::uint64_t number) {
    std::ostringstream output;
    output << "WAL-" << std::setw(6) << std::setfill('0') << number << ".log";
    return output.str();
}

Status ReplayAfterBoundary(const std::string& path,
                           std::uint64_t persisted_sequence,
                           const WalRecordCallback& callback,
                           std::uint64_t* max_sequence,
                           WalReplayInfo* replay_info) {
    return ReplayWal(
        path,
        [&](const WalRecord& record) {
            const auto last_sequence =
                record.first_sequence +
                static_cast<std::uint64_t>(record.batch.size()) - 1U;
            if (last_sequence <= persisted_sequence) {
                return Status::Ok();
            }
            if (record.first_sequence <= persisted_sequence) {
                return Status::Corruption("checkpoint falls inside WAL batch");
            }
            return callback(record);
        },
        max_sequence, replay_info);
}

// Repair only a confirmed EOF-truncated record. A complete record with a bad
// header or CRC is corruption and must never be silently discarded.
Status RepairTruncatedTail(const std::string& path, std::uint64_t valid_bytes) {
    if (valid_bytes > static_cast<std::uint64_t>(std::numeric_limits<off_t>::max())) {
        return Status::Corruption("valid WAL offset is too large");
    }
    const int fd = ::open(path.c_str(), O_WRONLY | O_CLOEXEC);
    if (fd < 0) {
        return Status::IOError("open WAL for tail repair failed: " + path);
    }
    Status status = Status::Ok();
    while (::ftruncate(fd, static_cast<off_t>(valid_bytes)) != 0) {
        if (errno == EINTR) continue;
        status = Status::IOError("truncate WAL tail failed: " + path);
        break;
    }
    if (status.ok()) {
        status = SyncFile(fd, path);
    }
    if (::close(fd) != 0 && errno != EINTR && status.ok()) {
        status = Status::IOError("close repaired WAL failed: " + path);
    }
    return status;
}

}  // namespace

std::string SegmentedWal::SegmentPath(std::uint64_t number) const {
    return (fs::path(directory_) / SegmentName(number)).string();
}

SegmentedWal::~SegmentedWal() { (void)Close(); }

std::uint64_t SegmentedWal::active_segment() const noexcept {
    std::lock_guard lock(mutex_);
    return active_segment_;
}

std::vector<WalSegmentInfo> SegmentedWal::List(const std::string& directory) {
    std::vector<WalSegmentInfo> result;
    const std::regex pattern(R"(WAL-([0-9]{6})\.log)");
    std::error_code error;
    for (const auto& entry : fs::directory_iterator(directory, error)) {
        if (error) {
            break;
        }
        std::smatch match;
        const std::string name = entry.path().filename().string();
        if (!std::regex_match(name, match, pattern)) {
            continue;
        }

        WalSegmentInfo info;
        info.number = std::stoull(match[1].str());
        info.path = entry.path().string();
        info.bytes = entry.file_size(error);
        if (error) {
            info.bytes = 0U;
            error.clear();
        }
        result.push_back(std::move(info));
    }
    std::sort(result.begin(), result.end(),
              [](const auto& left, const auto& right) {
                  return left.number < right.number;
              });
    return result;
}

Status SegmentedWal::Open(const std::string& directory,
                          std::size_t rotate_bytes) {
    std::lock_guard lock(mutex_);
    directory_ = directory;
    rotate_bytes_ = std::max<std::size_t>(1024U, rotate_bytes);
    const auto segments = List(directory);
    active_segment_ = segments.empty() ? 1U : segments.back().number;
    return writer_.Open(SegmentPath(active_segment_));
}

Status SegmentedWal::Rotate() {
    Status status = writer_.Sync();
    if (!status.ok()) return status;
    status = writer_.Close();
    if (!status.ok()) return status;
    ++active_segment_;
    return writer_.Open(SegmentPath(active_segment_));
}

Status SegmentedWal::Append(std::uint64_t first_sequence,
                            const WriteBatch& batch, SyncMode mode) {
    std::lock_guard lock(mutex_);
    Status status = writer_.Append(first_sequence, batch, mode);
    if (!status.ok()) return status;

    // Rotation decision from the in-memory byte counter. The previous
    // implementation issued a stat() after every append, which was a
    // measurable share of the WAL hot path at small record sizes.
    if (writer_.bytes_written() >= rotate_bytes_) {
        return Rotate();
    }
    return Status::Ok();
}

Status SegmentedWal::Sync() {
    std::lock_guard lock(mutex_);
    return writer_.Sync();
}

Status SegmentedWal::Close() {
    std::lock_guard lock(mutex_);
    return writer_.Close();
}

Status SegmentedWal::Replay(const std::string& directory,
                            std::uint64_t persisted_sequence,
                            const WalRecordCallback& callback,
                            std::uint64_t* max_sequence) {
    std::uint64_t maximum = persisted_sequence;
    const auto segments = List(directory);
    if (segments.empty()) {
        const std::string legacy = (fs::path(directory) / "MINIKV.wal").string();
        if (!fs::exists(legacy)) {
            if (max_sequence != nullptr) *max_sequence = maximum;
            return Status::Ok();
        }
        WalReplayInfo info;
        const Status status = ReplayAfterBoundary(
            legacy, persisted_sequence, callback, max_sequence, &info);
        if (!status.ok()) return status;
        return info.truncated_tail
                   ? RepairTruncatedTail(legacy, info.valid_bytes)
                   : Status::Ok();
    }

    // Validate all segments before modifying any of them. A later checksum
    // failure must not cause earlier files to be repaired as a side effect.
    std::vector<std::pair<std::string, std::uint64_t>> tails_to_repair;
    for (const auto& segment : segments) {
        std::uint64_t local_maximum = 0U;
        WalReplayInfo info;
        Status status = ReplayAfterBoundary(segment.path, persisted_sequence,
                                            callback, &local_maximum, &info);
        if (!status.ok()) return status;
        if (info.truncated_tail) {
            tails_to_repair.emplace_back(segment.path, info.valid_bytes);
        }
        maximum = std::max(maximum, local_maximum);
    }
    for (const auto& [path, valid_bytes] : tails_to_repair) {
        const Status status = RepairTruncatedTail(path, valid_bytes);
        if (!status.ok()) return status;
    }
    if (max_sequence != nullptr) {
        *max_sequence = maximum;
    }
    return Status::Ok();
}

Status SegmentedWal::Reclaim(std::uint64_t persisted_sequence) {
    std::lock_guard lock(mutex_);
    const auto segments = List(directory_);
    for (const auto& segment : segments) {
        if (segment.number == active_segment_) {
            continue;
        }

        std::uint64_t maximum = 0U;
        Status status = ReplayWal(
            segment.path,
            [&](const WalRecord& record) {
                maximum = std::max(
                    maximum,
                    record.first_sequence +
                        static_cast<std::uint64_t>(record.batch.size()) - 1U);
                return Status::Ok();
            },
            &maximum);
        if (!status.ok()) return status;

        if (maximum != 0U && maximum <= persisted_sequence) {
            std::error_code error;
            fs::remove(segment.path, error);
            if (error) {
                return Status::IOError("remove old WAL segment failed: " +
                                       error.message());
            }
        }
    }
    return Status::Ok();
}

Status SaveCheckpointAtomic(const std::string& directory,
                            const CheckpointState& state) {
    std::string payload;
    coding::PutFixed64(&payload, state.persisted_sequence);
    coding::PutFixed64(&payload, state.next_file_number);
    coding::PutFixed64(&payload, state.next_wal_number);
    coding::PutFixed32(&payload, Crc32c(payload));

    const std::string temporary = (fs::path(directory) / "CHECKPOINT.tmp").string();
    const std::string final = (fs::path(directory) / "CHECKPOINT").string();
    const int fd = ::open(temporary.c_str(), O_CREAT | O_TRUNC | O_WRONLY | O_CLOEXEC,
                          0644);
    if (fd < 0) {
        return Status::IOError("open checkpoint tmp failed");
    }

    Status status = WriteAll(fd, payload, temporary);
    if (status.ok()) {
        status = SyncFile(fd, temporary);
    }
    if (::close(fd) != 0 && status.ok()) {
        status = Status::IOError("close checkpoint tmp failed");
    }
    if (!status.ok()) {
        return status;
    }

    std::error_code error;
    fs::rename(temporary, final, error);
    if (error) {
        return Status::IOError("rename checkpoint failed: " + error.message());
    }
    return SyncDirectory(directory);
}

Status LoadCheckpoint(const std::string& directory, CheckpointState* state) {
    if (state == nullptr) {
        return Status::InvalidArgument("checkpoint state is null");
    }
    const fs::path path = fs::path(directory) / "CHECKPOINT";
    if (!fs::exists(path)) {
        return Status::NotFound("checkpoint absent");
    }

    std::ifstream input(path, std::ios::binary);
    std::string bytes((std::istreambuf_iterator<char>(input)), {});
    if (bytes.size() != 28U) {
        return Status::Corruption("checkpoint size invalid");
    }

    std::uint32_t stored_crc = 0U;
    if (!coding::DecodeFixed32(bytes, 24U, &stored_crc) ||
        Crc32c(std::string_view(bytes).substr(0U, 24U)) != stored_crc) {
        return Status::Corruption("checkpoint checksum mismatch");
    }
    if (!coding::DecodeFixed64(bytes, 0U, &state->persisted_sequence) ||
        !coding::DecodeFixed64(bytes, 8U, &state->next_file_number) ||
        !coding::DecodeFixed64(bytes, 16U, &state->next_wal_number)) {
        return Status::Corruption("checkpoint decode failed");
    }
    return Status::Ok();
}

}  // namespace minikv
