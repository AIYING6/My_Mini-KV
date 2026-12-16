#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "minikv/status.h"

namespace minikv {

enum class ValueType : unsigned char {
    kPut = 1,
    kDelete = 2,
};

struct WriteOperation {
    ValueType type{ValueType::kPut};
    std::string key;
    std::string value;
};

class WriteBatch final {
  public:
    Status Put(std::string key, std::string value);
    Status Delete(std::string key);
    Status Append(const WriteBatch& other);
    [[nodiscard]] std::size_t approximate_size() const noexcept;

    [[nodiscard]] bool empty() const noexcept { return operations_.empty(); }
    [[nodiscard]] std::size_t size() const noexcept { return operations_.size(); }
    [[nodiscard]] const std::vector<WriteOperation>& operations() const noexcept {
        return operations_;
    }
    void Clear() { operations_.clear(); }

  private:
    std::vector<WriteOperation> operations_;
};

}  // namespace minikv
