#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>

#include "minikv/db.h"
#include "test_support.h"

int main() {
    const auto dir = MakeTempDir("db_auto_compaction");
    minikv::DBOptions options;
    options.l0_compaction_trigger = 3U;
    options.group_commit_delay_us = 0U;

    std::unique_ptr<minikv::DB> db;
    MINIKV_CHECK(minikv::DB::Open(options, dir.string(), &db).ok());
    for (int i = 0; i < 3; ++i) {
        MINIKV_CHECK(db->Put("k", "v" + std::to_string(i)).ok());
        MINIKV_CHECK(db->Put("k" + std::to_string(i), "x").ok());
        MINIKV_CHECK(db->Flush().ok());
    }

    // Auto compaction is asynchronous: Flush waits for its SSTable, not for
    // a subsequently scheduled compaction. Poll a bounded window for the background job.
    for (int i = 0; i < 300 && db->compaction_count() == 0U; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    MINIKV_CHECK(db->compaction_count() >= 1U);
    MINIKV_CHECK(db->level_file_count(0U) == 0U);
    MINIKV_CHECK(db->level_file_count(1U) == 1U);

    std::string value;
    MINIKV_CHECK(db->Get("k", &value).ok() && value == "v2");
    MINIKV_CHECK(db->Get("k0", &value).ok() && value == "x");
    MINIKV_CHECK(db->Get("k2", &value).ok() && value == "x");
    MINIKV_CHECK(db->Close().ok());

    std::filesystem::remove_all(dir);
    return EXIT_SUCCESS;
}
