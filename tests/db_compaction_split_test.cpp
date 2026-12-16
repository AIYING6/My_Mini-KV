#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>

#include "minikv/db.h"
#include "test_support.h"

int main() {
    const auto dir = MakeTempDir("db_compaction_split");
    minikv::DBOptions options;
    options.l0_compaction_trigger = 1000U;
    options.sstable_block_bytes = 4096U;
    options.compaction_output_file_bytes = 8192U;

    std::unique_ptr<minikv::DB> db;
    MINIKV_CHECK(minikv::DB::Open(options, dir.string(), &db).ok());

    constexpr int kKeys = 120;
    const std::string payload_a(1024U, 'a');
    const std::string payload_b(1024U, 'b');
    for (int i = 0; i < kKeys; ++i) {
        MINIKV_CHECK(db->Put("key-" + std::to_string(1000 + i), payload_a + std::to_string(i)).ok());
    }
    MINIKV_CHECK(db->Flush().ok());
    for (int i = 0; i < kKeys; ++i) {
        if ((i % 3) == 0) {
            MINIKV_CHECK(db->Put("key-" + std::to_string(1000 + i), payload_b + std::to_string(i)).ok());
        }
    }
    MINIKV_CHECK(db->Flush().ok());
    MINIKV_CHECK(db->level_file_count(0U) == 2U);

    MINIKV_CHECK(db->Compact().ok());
    MINIKV_CHECK(db->level_file_count(0U) == 0U);
    MINIKV_CHECK(db->level_file_count(1U) > 1U);

    for (int i = 0; i < kKeys; ++i) {
        std::string value;
        MINIKV_CHECK(db->Get("key-" + std::to_string(1000 + i), &value).ok());
        const std::string expected = ((i % 3) == 0 ? payload_b : payload_a) + std::to_string(i);
        MINIKV_CHECK(value == expected);
    }

    MINIKV_CHECK(db->Close().ok());
    std::filesystem::remove_all(dir);
    return EXIT_SUCCESS;
}
