#include <cstdlib>
#include <vector>

#include "minikv/version_set.h"
#include "test_support.h"

int main() {
    std::vector<minikv::TableDescriptor> tables = {
        {4U, 1U, 40U, 10U, 20U, "m", "z"},
        {2U, 0U, 20U, 3U, 5U, "d", "f"},
        {1U, 0U, 10U, 1U, 2U, "a", "c"},
        {3U, 1U, 30U, 6U, 9U, "g", "l"},
    };
    minikv::Version version(std::move(tables));
    MINIKV_CHECK(version.size() == 4U);
    MINIKV_CHECK(version.LevelFileCount(0U) == 2U);
    MINIKV_CHECK(version.LevelFileCount(1U) == 2U);
    const auto l0 = version.LevelFiles(0U);
    const auto l1 = version.LevelFiles(1U);
    MINIKV_CHECK(l0[0].file_number == 1U && l0[1].file_number == 2U);
    MINIKV_CHECK(l1[0].smallest_key == "g" && l1[1].smallest_key == "m");
    MINIKV_CHECK(l1[0].MayContain("h"));
    MINIKV_CHECK(!l1[0].MayContain("z"));

    const auto candidates_b = version.LookupCandidates("b");
    MINIKV_CHECK(candidates_b.size() == 1U);
    MINIKV_CHECK(candidates_b[0]->level == 0U && candidates_b[0]->file_number == 1U);
    const auto candidates_h = version.LookupCandidates("h");
    MINIKV_CHECK(candidates_h.size() == 1U);
    MINIKV_CHECK(candidates_h[0]->level == 1U && candidates_h[0]->file_number == 3U);
    const auto candidates_n = version.LookupCandidates("n");
    MINIKV_CHECK(candidates_n.size() == 1U);
    MINIKV_CHECK(candidates_n[0]->level == 1U && candidates_n[0]->file_number == 4U);

    const auto manifest = minikv::VersionSet::ToManifestState(version, 5U, 20U);
    MINIKV_CHECK(manifest.next_file_number == 5U);
    MINIKV_CHECK(manifest.last_sequence == 20U);
    MINIKV_CHECK(manifest.tables.size() == 4U);
    return EXIT_SUCCESS;
}
