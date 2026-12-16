#include <cstdlib>
#include <string>
#include <vector>

#include "minikv/sstable.h"
#include "test_support.h"

int main() {
    minikv::DataBlockBuilder builder(3U);
    MINIKV_CHECK(builder.Add("alpha", {1U, false, "one"}).ok());
    MINIKV_CHECK(builder.Add("alpine", {2U, false, "two"}).ok());
    MINIKV_CHECK(builder.Add("beta", {3U, true, {}}).ok());
    MINIKV_CHECK(builder.entry_count() == 3U);

    std::vector<std::pair<std::string, minikv::MemEntry>> decoded;
    MINIKV_CHECK(minikv::DecodeDataBlock(builder.Finish(), &decoded).ok());
    MINIKV_CHECK(decoded.size() == 3U);
    MINIKV_CHECK(decoded[0].first == "alpha");
    MINIKV_CHECK(decoded[1].first == "alpine");
    MINIKV_CHECK(decoded[2].second.tombstone);
    MINIKV_CHECK(decoded[1].second.sequence == 2U);
    return EXIT_SUCCESS;
}
