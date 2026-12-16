#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>

#include "minikv/db.h"
#include "test_support.h"

int main() {
    const auto dir = MakeTempDir("db_close_drain");
    minikv::DBOptions options;
    options.memtable_flush_bytes = 96U;
    options.l0_compaction_trigger = 100U;
    options.group_commit_delay_us = 0U;
    options.background_test_delay_us = 50'000U;

    std::unique_ptr<minikv::DB> db;
    MINIKV_CHECK(minikv::DB::Open(options, dir.string(), &db).ok());
    MINIKV_CHECK(db->Put("alpha", std::string(256U, 'A')).ok());
    MINIKV_CHECK(db->Put("beta", "B").ok());
    // Close 必须等待已经排队的 Writer、Flush 和必要后台状态到达安全边界。
    MINIKV_CHECK(db->Close().ok());
    db.reset();

    MINIKV_CHECK(minikv::DB::Open(options, dir.string(), &db).ok());
    std::string value;
    MINIKV_CHECK(db->Get("alpha", &value).ok() && value.size() == 256U);
    MINIKV_CHECK(db->Get("beta", &value).ok() && value == "B");
    MINIKV_CHECK(db->Close().ok());
    db.reset();
    std::filesystem::remove_all(dir);
    return EXIT_SUCCESS;
}
