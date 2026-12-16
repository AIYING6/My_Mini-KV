#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>
namespace minikv {
class Arena final {
 public:
  explicit Arena(std::size_t block_bytes = 4096U);
  void* Allocate(std::size_t bytes);
  void* AllocateAligned(std::size_t bytes, std::size_t alignment = alignof(std::max_align_t));
  [[nodiscard]] std::size_t memory_usage() const noexcept { return memory_usage_; }
  [[nodiscard]] std::size_t block_count() const noexcept { return blocks_.size(); }
 private:
  void AllocateBlock(std::size_t bytes);
  std::size_t block_bytes_;
  std::vector<std::unique_ptr<std::byte[]>> blocks_;
  std::byte* current_{nullptr};
  std::size_t remaining_{0U};
  std::size_t memory_usage_{0U};
};
}
