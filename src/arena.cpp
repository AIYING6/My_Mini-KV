#include "minikv/arena.h"
#include <algorithm>
#include <cstdint>
#include <new>
namespace minikv {
Arena::Arena(std::size_t block_bytes) : block_bytes_(std::max<std::size_t>(256U, block_bytes)) {}
void Arena::AllocateBlock(std::size_t bytes) {
  const std::size_t n = std::max(block_bytes_, bytes);
  auto block = std::make_unique<std::byte[]>(n);
  current_ = block.get(); remaining_ = n; memory_usage_ += n; blocks_.push_back(std::move(block));
}
void* Arena::Allocate(std::size_t bytes) { return AllocateAligned(bytes, alignof(std::max_align_t)); }
void* Arena::AllocateAligned(std::size_t bytes, std::size_t alignment) {
  if (bytes == 0U) bytes = 1U;
  if (alignment == 0U || (alignment & (alignment - 1U)) != 0U) throw std::bad_alloc();
  auto fit=[&]() -> void* {
    if (current_ == nullptr) return nullptr;
    const auto addr = reinterpret_cast<std::uintptr_t>(current_);
    const auto aligned = (addr + alignment - 1U) & ~(static_cast<std::uintptr_t>(alignment) - 1U);
    const std::size_t padding = static_cast<std::size_t>(aligned - addr);
    if (padding + bytes > remaining_) return nullptr;
    auto* out = reinterpret_cast<void*>(aligned);
    current_ += padding + bytes; remaining_ -= padding + bytes; return out;
  };
  if (void* p=fit()) return p;
  AllocateBlock(bytes + alignment);
  if (void* p=fit()) return p;
  throw std::bad_alloc();
}
}
