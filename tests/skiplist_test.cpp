#include <cstdlib>

#include "minikv/skiplist.h"
#include "test_support.h"

int main() {
    minikv::SkipList list;
    list.Put("c", {3U, false, "3"});
    list.Put("a", {1U, false, "1"});
    list.Put("b", {2U, false, "2"});
    MINIKV_CHECK(list.size() == 3U);
    MINIKV_CHECK(list.Get("a") != nullptr);
    MINIKV_CHECK(list.Get("a")->value == "1");

    const auto scan = list.Scan("a", "c");
    MINIKV_CHECK(scan.size() == 2U);
    MINIKV_CHECK(scan[0].first == "a");
    MINIKV_CHECK(scan[1].first == "b");

    list.Put("b", {4U, false, "22"});
    MINIKV_CHECK(list.size() == 3U);
    MINIKV_CHECK(list.Get("b")->sequence == 4U);
    return EXIT_SUCCESS;
}
