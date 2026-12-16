#include "minikv/file_io.h"

#include <cerrno>
#include <cstring>
#include <filesystem>
#include <fcntl.h>
#include <unistd.h>

namespace minikv {
namespace {

Status IoError(std::string_view operation, const std::string& path, int error) {
    if (error == ENOSPC) {
        return Status::NoSpace(std::string(operation) + " " + path + ": " +
                               std::strerror(error));
    }
    return Status::IOError(std::string(operation) + " " + path + ": " +
                           std::strerror(error));
}

}  // namespace

Status WriteAll(int fd, std::string_view data, const std::string& path) {
    std::size_t done = 0U;
    while (done < data.size()) {
        const ssize_t count = ::write(fd, data.data() + done, data.size() - done);
        if (count > 0) {
            done += static_cast<std::size_t>(count);
            continue;
        }
        if (count < 0 && errno == EINTR) {
            continue;
        }
        return IoError("write", path, errno);
    }
    return Status::Ok();
}

Status PreadAll(int fd, std::uint64_t offset, void* buffer, std::size_t bytes,
                const std::string& path) {
    auto* output = static_cast<unsigned char*>(buffer);
    std::size_t done = 0U;
    while (done < bytes) {
        const auto position = static_cast<off_t>(offset + done);
        const ssize_t count = ::pread(fd, output + done, bytes - done, position);
        if (count > 0) {
            done += static_cast<std::size_t>(count);
            continue;
        }
        if (count == 0) {
            return Status::Corruption("unexpected EOF while reading " + path);
        }
        if (errno == EINTR) {
            continue;
        }
        return IoError("pread", path, errno);
    }
    return Status::Ok();
}

Status SyncFile(int fd, const std::string& path) {
    while (::fdatasync(fd) != 0) {
        if (errno == EINTR) {
            continue;
        }
        return IoError("fdatasync", path, errno);
    }
    return Status::Ok();
}

Status SyncDirectory(const std::string& directory) {
    const int fd = ::open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) {
        return IoError("open directory", directory, errno);
    }

    Status status = Status::Ok();
    while (::fsync(fd) != 0) {
        if (errno == EINTR) {
            continue;
        }
        status = IoError("fsync directory", directory, errno);
        break;
    }
    if (::close(fd) != 0 && status.ok()) {
        status = IoError("close directory", directory, errno);
    }
    return status;
}

Status PreadRandomAccessFile::Open(
    const std::string& path, std::unique_ptr<PreadRandomAccessFile>* out) {
    if (out == nullptr) {
        return Status::InvalidArgument("out is null");
    }
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return IoError("open", path, errno);
    }
    out->reset(new PreadRandomAccessFile(fd, path));
    return Status::Ok();
}

PreadRandomAccessFile::~PreadRandomAccessFile() {
    if (fd_ >= 0) {
        (void)::close(fd_);
    }
}

Status PreadRandomAccessFile::Read(std::uint64_t offset, void* buffer,
                                   std::size_t bytes) const {
    return PreadAll(fd_, offset, buffer, bytes, path_);
}

IoBackendInfo DetectIoBackend() {
    IoBackendInfo info;
    info.io_uring_available =
        std::filesystem::exists("/proc/sys/kernel/io_uring_disabled");
    info.selected = "pread";
    info.note = info.io_uring_available
                    ? "kernel exposes io_uring controls; pread remains the verified baseline"
                    : "io_uring availability not proven; using pread baseline";
    return info;
}

}  // namespace minikv
