#include <cstdlib>
#include <vector>

#include "minikv/sstable.h"
#include "test_support.h"

int main() {
    minikv::DataBlockBuilder builder(2U);
    MINIKV_CHECK(builder.Add("aa0", {1U, false, "0"}).ok());
    MINIKV_CHECK(builder.Add("aa1", {2U, false, "1"}).ok());
    MINIKV_CHECK(builder.Add("aa2", {3U, false, "2"}).ok());
    MINIKV_CHECK(builder.Add("aa3", {4U, false, "3"}).ok());
    MINIKV_CHECK(builder.Add("aa4", {5U, false, "4"}).ok());
    MINIKV_CHECK(builder.restart_count() == 3U);

    std::vector<std::pair<std::string, minikv::MemEntry>> decoded;
    std::vector<std::uint32_t> restarts;
    MINIKV_CHECK(minikv::DecodeDataBlock(builder.Finish(), &decoded, &restarts).ok());
    MINIKV_CHECK(restarts.size() == 3U);
    MINIKV_CHECK(restarts.front() == 0U);
    MINIKV_CHECK(restarts[1] > restarts[0]);
    MINIKV_CHECK(restarts[2] > restarts[1]);
    MINIKV_CHECK(decoded.size() == 5U);
    return EXIT_SUCCESS;
}
