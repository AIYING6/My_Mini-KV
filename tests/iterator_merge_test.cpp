#include <cstdlib>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "minikv/iterator.h"
#include "test_support.h"

int main() {
    using Pair = std::pair<std::string, minikv::MemEntry>;
    std::vector<std::unique_ptr<minikv::InternalIterator>> children;
    children.push_back(std::make_unique<minikv::VectorIterator>(
        std::vector<Pair>{{"a", {1U, false, "a1"}},
                          {"c", {3U, false, "c3"}},
                          {"e", {5U, false, "e5"}}}));
    children.push_back(std::make_unique<minikv::VectorIterator>(
        std::vector<Pair>{{"a", {4U, false, "a4"}},
                          {"b", {2U, false, "b2"}},
                          {"e", {6U, true, ""}}}));

    minikv::MergingIterator it(std::move(children));
    MINIKV_CHECK(it.status().ok());
    MINIKV_CHECK(it.Valid());
    MINIKV_CHECK(it.key() == "a");
    MINIKV_CHECK(it.entry().sequence == 4U && it.entry().value == "a4");
    it.Next();
    MINIKV_CHECK(it.Valid() && it.key() == "b");
    it.Next();
    MINIKV_CHECK(it.Valid() && it.key() == "c");
    it.Next();
    MINIKV_CHECK(it.Valid() && it.key() == "e");
    MINIKV_CHECK(it.entry().sequence == 6U && it.entry().tombstone);
    it.Next();
    MINIKV_CHECK(!it.Valid());

    return EXIT_SUCCESS;
}
