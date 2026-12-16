#include "minikv/write_batch.h"

#include <cstdint>
#include <string_view>
#include <utility>

namespace minikv {
namespace {

Status ValidateKey(std::string_view key) {
    if (key.empty()) {
        return Status::InvalidArgument("key must not be empty");
    }
    constexpr std::size_t kMaxKeyBytes = 1U << 20U;
    if (key.size() > kMaxKeyBytes) {
        return Status::InvalidArgument("key exceeds 1 MiB limit");
    }
    return Status::Ok();
}

}  // namespace

Status WriteBatch::Put(std::string key, std::string value) {
    const Status status = ValidateKey(key);
    if (!status.ok()) {
        return status;
    }
    operations_.push_back(
        WriteOperation{ValueType::kPut, std::move(key), std::move(value)});
    return Status::Ok();
}

Status WriteBatch::Delete(std::string key) {
    const Status status = ValidateKey(key);
    if (!status.ok()) {
        return status;
    }
    operations_.push_back(WriteOperation{ValueType::kDelete, std::move(key), {}});
    return Status::Ok();
}

Status WriteBatch::Append(const WriteBatch& other) {
    operations_.insert(operations_.end(), other.operations_.begin(),
                       other.operations_.end());
    return Status::Ok();
}

std::size_t WriteBatch::approximate_size() const noexcept {
    std::size_t bytes = sizeof(std::uint32_t);
    for (const auto& operation : operations_) {
        bytes += 1U + sizeof(std::uint32_t) * 2U + operation.key.size() +
                 operation.value.size();
    }
    return bytes;
}

}  // namespace minikv
