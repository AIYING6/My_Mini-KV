#include "minikv/file_lock.h"

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <sys/file.h>
#include <unistd.h>

namespace minikv {
namespace {

Status ErrnoStatus(const std::string& operation, const std::string& path,
                   int error) {
    return Status::IOError(operation + " " + path + ": " + std::strerror(error));
}

}  // namespace

FileLock::~FileLock() {
    (void)Release();
}

Status FileLock::Acquire(const std::string& path) {
    if (held()) {
        return Status::Busy("database lock is already held");
    }
    const int fd = ::open(path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0644);
    if (fd < 0) {
        return ErrnoStatus("open lock", path, errno);
    }
    if (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
        const int error = errno;
        (void)::close(fd);
        if (error == EWOULDBLOCK) {
            return Status::Busy("another process already owns the database lock");
        }
        return ErrnoStatus("flock", path, error);
    }
    fd_ = fd;
    path_ = path;
    return Status::Ok();
}

Status FileLock::Release() {
    if (!held()) {
        return Status::Ok();
    }
    const int fd = fd_;
    const std::string path = path_;
    fd_ = -1;
    path_.clear();

    Status status = Status::Ok();
    if (::flock(fd, LOCK_UN) != 0) {
        status = ErrnoStatus("flock unlock", path, errno);
    }
    if (::close(fd) != 0 && status.ok()) {
        status = ErrnoStatus("close lock", path, errno);
    }
    return status;
}

}  // namespace minikv
