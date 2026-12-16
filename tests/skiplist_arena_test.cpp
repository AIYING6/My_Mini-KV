#include <cstdint>
#include <string>

#include "minikv/skiplist.h"
#include "test_support.h"

int main() {
    minikv::SkipList skiplist;
    for (std::uint64_t i = 1; i <= 100; ++i) {
        skiplist.Put("k" + std::to_string(i), {i, false, "v"});
    }
    MINIKV_CHECK(skiplist.size() == 100U);
    MINIKV_CHECK(skiplist.arena_memory_usage() > 0U);
    MINIKV_CHECK(skiplist.Get("k50") != nullptr);
    return 0;
}
