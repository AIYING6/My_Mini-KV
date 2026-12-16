#include <cstdlib>
#include <string>
#include <vector>

#include "minikv/bloom_filter.h"
#include "test_support.h"

int main() {
    minikv::BloomFilter bloom(10);
    const std::vector<std::string> keys{"alpha", "beta", "gamma", "delta"};
    const auto filter = bloom.Build(keys);
    MINIKV_CHECK(!filter.empty());
    for (const auto& key : keys) {
        MINIKV_CHECK(bloom.MayContain(filter, key));
    }

    std::size_t negatives = 0;
    for (int i = 0; i < 100; ++i) {
        if (!bloom.MayContain(filter, "missing-" + std::to_string(i))) {
            ++negatives;
        }
    }
    MINIKV_CHECK(negatives > 0);
    return EXIT_SUCCESS;
}
