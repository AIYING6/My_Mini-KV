#include <chrono>
#include <filesystem>
#include <memory>
#include <thread>

#include "minikv/db.h"
#include "test_support.h"

int main() {
    auto dir = MakeTempDir("leveled_multilevel");
    minikv::DBOptions options;
    options.l0_compaction_trigger = 2U;
    // Keep the target deliberately small so one L0 compaction creates enough
    // pressure to exercise more than one level. The background worker is free
    // to continue from L2 to L3 before this test observes the intermediate L2
    // state, so the contract is "reached L2 or deeper", not "L2 exists now".
    options.level1_target_bytes = 128U;
    options.level_size_multiplier = 2U;
    options.group_commit_delay_us = 0U;

    std::unique_ptr<minikv::DB> db;
    MINIKV_CHECK(minikv::DB::Open(options, dir.string(), &db).ok());

    for (int round = 0; round < 2; ++round) {
        for (int i = 0; i < 8; ++i) {
            MINIKV_CHECK(db->Put("k" + std::to_string(i),
                                 std::string(80, static_cast<char>('a' + round)))
                             .ok());
        }
        MINIKV_CHECK(db->Flush().ok());
    }

    auto reached_deep_level = [&db] {
        return db->level_file_count(2U) + db->level_file_count(3U) >= 1U;
    };
    for (int i = 0; i < 500 && !reached_deep_level(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    MINIKV_CHECK(reached_deep_level());

    std::string value;
    MINIKV_CHECK(db->Get("k3", &value).ok());
    MINIKV_CHECK(value == std::string(80, 'b'));
    MINIKV_CHECK(db->Close().ok());
    std::filesystem::remove_all(dir);
    return 0;
}
