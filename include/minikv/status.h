#pragma once

#include <string>
#include <string_view>
#include <utility>

namespace minikv {

enum class StatusCode {
    kOk = 0,
    kNotFound,
    kInvalidArgument,
    kCorruption,
    kIOError,
    kBusy,
    kNoSpace,
    kShutdown,
    kInternal,
};

class Status final {
  public:
    Status() = default;
    Status(StatusCode code, std::string message)
        : code_(code), message_(std::move(message)) {}

    [[nodiscard]] static Status Ok() { return {}; }
    [[nodiscard]] static Status NotFound(std::string message) {
        return {StatusCode::kNotFound, std::move(message)};
    }
    [[nodiscard]] static Status InvalidArgument(std::string message) {
        return {StatusCode::kInvalidArgument, std::move(message)};
    }
    [[nodiscard]] static Status Corruption(std::string message) {
        return {StatusCode::kCorruption, std::move(message)};
    }
    [[nodiscard]] static Status IOError(std::string message) {
        return {StatusCode::kIOError, std::move(message)};
    }
    [[nodiscard]] static Status Busy(std::string message) {
        return {StatusCode::kBusy, std::move(message)};
    }
    [[nodiscard]] static Status NoSpace(std::string message) {
        return {StatusCode::kNoSpace, std::move(message)};
    }
    [[nodiscard]] static Status Shutdown(std::string message) {
        return {StatusCode::kShutdown, std::move(message)};
    }
    [[nodiscard]] static Status Internal(std::string message) {
        return {StatusCode::kInternal, std::move(message)};
    }

    [[nodiscard]] bool ok() const noexcept { return code_ == StatusCode::kOk; }
    [[nodiscard]] StatusCode code() const noexcept { return code_; }
    [[nodiscard]] std::string_view message() const noexcept { return message_; }
    [[nodiscard]] std::string ToString() const;

  private:
    StatusCode code_{StatusCode::kOk};
    std::string message_;
};

}  // namespace minikv
