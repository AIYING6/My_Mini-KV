#include <cstdlib>
#include <string>

#include "minikv/memtable.h"
#include "test_support.h"

int main() {
    minikv::MemTable table;
    table.Put("a", "v1", 1U);
    table.Put("a", "v3", 3U);
    table.Delete("a", 5U);
    table.Put("b", "b2", 2U);

    MINIKV_CHECK(table.size() == 2U);
    MINIKV_CHECK(table.version_count() == 4U);

    auto got = table.Get("a");
    MINIKV_CHECK(got.found && got.tombstone && got.sequence == 5U);

    got = table.Get("a", 4U);
    MINIKV_CHECK(got.found && !got.tombstone && got.sequence == 3U &&
                 got.value == "v3");
    got = table.Get("a", 2U);
    MINIKV_CHECK(got.found && got.sequence == 1U && got.value == "v1");
    got = table.Get("a", 0U);
    MINIKV_CHECK(!got.found);

    const auto all = table.AllVersions();
    MINIKV_CHECK(all.size() == 4U);
    MINIKV_CHECK(all[0].first == "a" && all[0].second.sequence == 5U);
    MINIKV_CHECK(all[1].first == "a" && all[1].second.sequence == 3U);
    MINIKV_CHECK(all[2].first == "a" && all[2].second.sequence == 1U);
    MINIKV_CHECK(all[3].first == "b" && all[3].second.sequence == 2U);

    const auto visible = table.Scan("", "", 4U, 0U);
    MINIKV_CHECK(visible.size() == 2U);
    MINIKV_CHECK(visible[0].first == "a" && visible[0].second.sequence == 3U);
    MINIKV_CHECK(visible[1].first == "b" && visible[1].second.sequence == 2U);
    return EXIT_SUCCESS;
}
