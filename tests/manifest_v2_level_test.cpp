#include <cstdlib>
#include <filesystem>

#include "minikv/manifest.h"
#include "test_support.h"

int main() {
    const auto dir = MakeTempDir("manifest_v2_level");
    minikv::ManifestState state;
    state.next_file_number = 9U;
    state.last_sequence = 88U;
    state.tables = {
        {7U, 0U, 111U, 1U, 44U, "aa", "mm"},
        {8U, 1U, 222U, 45U, 88U, "nn", "zz"},
    };
    MINIKV_CHECK(minikv::Manifest::Save(dir.string(), state).ok());

    minikv::ManifestState loaded;
    MINIKV_CHECK(minikv::Manifest::LoadOrCreate(dir.string(), &loaded).ok());
    MINIKV_CHECK(loaded.tables.size() == 2U);
    MINIKV_CHECK(loaded.tables[0].level == 0U);
    MINIKV_CHECK(loaded.tables[1].level == 1U);
    MINIKV_CHECK(loaded.tables[1].file_size == 222U);
    MINIKV_CHECK(loaded.tables[1].smallest_sequence == 45U);
    MINIKV_CHECK(loaded.tables[1].largest_sequence == 88U);
    MINIKV_CHECK(loaded.tables[1].smallest_key == "nn");
    MINIKV_CHECK(loaded.tables[1].largest_key == "zz");
    std::filesystem::remove_all(dir);
    return EXIT_SUCCESS;
}
