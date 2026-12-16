#include <atomic>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

#include "minikv/block_cache.h"
#include "test_support.h"

int main() {
    minikv::BlockCache cache(1U << 20U, 16U);
    MINIKV_CHECK(cache.shard_count() == 16U);

    for (std::uint64_t i = 0; i < 256U; ++i) {
        cache.Put({i % 8U, i * 4096U}, "value-" + std::to_string(i));
    }

    std::atomic_bool ok{true};
    std::vector<std::thread> threads;
    for (std::uint64_t t = 0; t < 8U; ++t) {
        threads.emplace_back([&cache, &ok, t] {
            for (std::uint64_t round = 0; round < 1000U; ++round) {
                const std::uint64_t i = (round * 17U + t * 13U) % 256U;
                std::string value;
                if (!cache.Get({i % 8U, i * 4096U}, &value) ||
                    value != "value-" + std::to_string(i)) {
                    ok.store(false, std::memory_order_relaxed);
                    return;
                }
            }
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }

    MINIKV_CHECK(ok.load(std::memory_order_relaxed));
    const auto before = cache.stats();
    MINIKV_CHECK(before.hits >= 8000U);
    MINIKV_CHECK(before.entries == 256U);

    cache.EraseFile(3U);
    for (std::uint64_t i = 0; i < 256U; ++i) {
        if (i % 8U != 3U) {
            continue;
        }
        std::string value;
        MINIKV_CHECK(!cache.Get({3U, i * 4096U}, &value));
    }
    return EXIT_SUCCESS;
}
