#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "minikv/status.h"

namespace minikv {

/** Write all bytes, retrying interrupted system calls. */
Status WriteAll(int fd, std::string_view data, const std::string& path);

/** Read exactly bytes with pread(2), retrying EINTR and rejecting early EOF. */
Status PreadAll(int fd, std::uint64_t offset, void* buffer, std::size_t bytes,
                const std::string& path);

/** Durably sync a regular file with fdatasync(2). */
Status SyncFile(int fd, const std::string& path);

/** fsync the containing directory after atomic rename/create operations. */
Status SyncDirectory(const std::string& directory);

class RandomAccessFile {
  public:
    virtual ~RandomAccessFile() = default;
    virtual Status Read(std::uint64_t offset, void* buffer, std::size_t bytes) const = 0;
};

class PreadRandomAccessFile final : public RandomAccessFile {
  public:
    static Status Open(const std::string& path,
                       std::unique_ptr<PreadRandomAccessFile>* out);
    ~PreadRandomAccessFile() override;

    Status Read(std::uint64_t offset, void* buffer, std::size_t bytes) const override;

  private:
    PreadRandomAccessFile(int fd, std::string path)
        : fd_(fd), path_(std::move(path)) {}

    int fd_;
    std::string path_;
};

struct IoBackendInfo {
    bool io_uring_available{false};
    std::string selected{"pread"};
    std::string note;
};

IoBackendInfo DetectIoBackend();

}  // namespace minikv
