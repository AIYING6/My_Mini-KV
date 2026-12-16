#pragma once

#include <string>

#include "minikv/status.h"

namespace minikv {

class FileLock final {
  public:
    FileLock() = default;
    ~FileLock();

    FileLock(const FileLock&) = delete;
    FileLock& operator=(const FileLock&) = delete;

    Status Acquire(const std::string& path);
    Status Release();
    [[nodiscard]] bool held() const noexcept { return fd_ >= 0; }

  private:
    int fd_{-1};
    std::string path_;
};

}  // namespace minikv
