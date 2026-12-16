#include <cstdlib>

#include "minikv/memtable.h"
#include "test_support.h"

int main() {
    minikv::MemTable table;
    table.Put("name", "alice", 1U);
    auto result = table.Get("name");
    MINIKV_CHECK(result.found);
    MINIKV_CHECK(!result.tombstone);
    MINIKV_CHECK(result.value == "alice");
    MINIKV_CHECK(result.sequence == 1U);

    table.Put("name", "bob", 2U);
    result = table.Get("name");
    MINIKV_CHECK(result.value == "bob");
    MINIKV_CHECK(result.sequence == 2U);

    table.Delete("name", 3U);
    result = table.Get("name");
    MINIKV_CHECK(result.found);
    MINIKV_CHECK(result.tombstone);
    MINIKV_CHECK(result.sequence == 3U);
    return EXIT_SUCCESS;
}
