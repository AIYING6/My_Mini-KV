#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>

#include "minikv/db.h"
#include "test_support.h"

int main() {
    const auto dir = MakeTempDir("db_background_compaction");
    minikv::DBOptions options;
    options.l0_compaction_trigger = 2U;
    options.group_commit_delay_us = 0U;

    std::unique_ptr<minikv::DB> db;
    MINIKV_CHECK(minikv::DB::Open(options, dir.string(), &db).ok());
    MINIKV_CHECK(db->Put("k", "v1").ok());
    MINIKV_CHECK(db->Put("a", "1").ok());
    MINIKV_CHECK(db->Flush().ok());
    MINIKV_CHECK(db->Put("k", "v2").ok());
    MINIKV_CHECK(db->Put("b", "2").ok());
    MINIKV_CHECK(db->Flush().ok());

    for (int i = 0; i < 300 && db->runtime_stats().background_compaction_count == 0U; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    const auto stats = db->runtime_stats();
    MINIKV_CHECK(stats.background_flush_count >= 2U);
    MINIKV_CHECK(stats.background_compaction_count >= 1U);
    MINIKV_CHECK(db->level_file_count(1U) == 1U);

    std::string value;
    MINIKV_CHECK(db->Get("k", &value).ok() && value == "v2");
    MINIKV_CHECK(db->Close().ok());
    db.reset();
    std::filesystem::remove_all(dir);
    return EXIT_SUCCESS;
}
