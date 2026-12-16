#include <cstdlib>
#include <string>

#include "minikv/block_cache.h"
#include "test_support.h"

int main() {
    minikv::BlockCache cache(8);
    cache.Put({1, 10}, "aaaa");
    cache.Put({1, 20}, "bbbb");

    std::string value;
    MINIKV_CHECK(cache.Get({1, 10}, &value) && value == "aaaa");
    cache.Put({1, 30}, "cccc");
    MINIKV_CHECK(!cache.Get({1, 20}, &value));
    MINIKV_CHECK(cache.Get({1, 10}, &value));
    MINIKV_CHECK(cache.Get({1, 30}, &value));

    const auto stats = cache.stats();
    MINIKV_CHECK(stats.evictions == 1);
    MINIKV_CHECK(stats.bytes <= 8);
    return EXIT_SUCCESS;
}
