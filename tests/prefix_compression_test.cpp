#include <cstdlib>
#include <string>
#include <vector>

#include "minikv/sstable.h"
#include "test_support.h"

int main() {
    minikv::DataBlockBuilder compressed(16U);
    MINIKV_CHECK(compressed.Add("user:100000:profile", {1U, false, "A"}).ok());
    MINIKV_CHECK(compressed.Add("user:100001:profile", {2U, false, "B"}).ok());
    MINIKV_CHECK(compressed.Add("user:100002:profile", {3U, false, "C"}).ok());

    const std::string payload = compressed.Finish();
    // Three full keys alone require 3 * 19 bytes = 57 bytes. The encoded block
    // has metadata too, but shared prefixes should still keep this teaching
    // case below a deliberately loose non-prefix representation estimate.
    const std::size_t naive_estimate =
        3U * (20U + 1U + std::string("user:100000:profile").size() + 1U) + 16U;
    MINIKV_CHECK(payload.size() < naive_estimate);

    std::vector<std::pair<std::string, minikv::MemEntry>> decoded;
    MINIKV_CHECK(minikv::DecodeDataBlock(payload, &decoded).ok());
    MINIKV_CHECK(decoded[2].first == "user:100002:profile");
    MINIKV_CHECK(decoded[2].second.value == "C");
    return EXIT_SUCCESS;
}
