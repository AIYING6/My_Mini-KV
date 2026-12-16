#include <cstdint>

#include "minikv/arena.h"
#include "test_support.h"

int main() {
    minikv::Arena arena(256);
    auto* ptr = arena.AllocateAligned(sizeof(std::uint64_t), alignof(std::uint64_t));
    MINIKV_CHECK(reinterpret_cast<std::uintptr_t>(ptr) % alignof(std::uint64_t) == 0U);
    MINIKV_CHECK(arena.block_count() >= 1U);
    MINIKV_CHECK(arena.memory_usage() >= 256U);
    return 0;
}
