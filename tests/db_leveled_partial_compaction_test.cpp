#include <chrono>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>

#include "minikv/db.h"
#include "test_support.h"

int main() {
    const auto directory = MakeTempDir("leveled_partial");
    minikv::DBOptions options;
    options.l0_compaction_trigger = 2;
    options.group_commit_delay_us = 0;

    std::unique_ptr<minikv::DB> db;
    MINIKV_CHECK(minikv::DB::Open(options, directory.string(), &db).ok());
    MINIKV_CHECK(db->Put("a", "A").ok());
    MINIKV_CHECK(db->Flush().ok());
    MINIKV_CHECK(db->Put("x", "X").ok());
    MINIKV_CHECK(db->Flush().ok());

    for (int i = 0; i < 400 && db->compaction_count() == 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    MINIKV_CHECK(db->compaction_count() >= 1U);
    MINIKV_CHECK(db->level_file_count(0U) == 1U);
    MINIKV_CHECK(db->level_file_count(1U) == 1U);

    std::string value;
    MINIKV_CHECK(db->Get("a", &value).ok() && value == "A");
    MINIKV_CHECK(db->Get("x", &value).ok() && value == "X");
    MINIKV_CHECK(db->Close().ok());
    std::filesystem::remove_all(directory);
    return 0;
}
