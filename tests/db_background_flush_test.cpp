#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>

#include "minikv/db.h"
#include "test_support.h"

int main() {
    const auto dir = MakeTempDir("db_background_flush");
    minikv::DBOptions options;
    options.memtable_flush_bytes = 96U;
    options.l0_compaction_trigger = 100U;
    options.group_commit_delay_us = 0U;
    options.background_test_delay_us = 100'000U;

    std::unique_ptr<minikv::DB> db;
    MINIKV_CHECK(minikv::DB::Open(options, dir.string(), &db).ok());

    MINIKV_CHECK(db->Put("big", std::string(256U, 'X')).ok());
    // 第一次写提交后，旧 Mutable 已经冻结成 Immutable；后台线程故意延迟。
    MINIKV_CHECK(db->immutable_memtable_entries() >= 1U);
    // 前台仍能写入新的 Mutable，而不是等待整个 SSTable Flush 完成。
    MINIKV_CHECK(db->Put("foreground", "continues").ok());
    MINIKV_CHECK(db->memtable_entries() >= 1U);

    for (int i = 0; i < 200 && db->runtime_stats().background_flush_count == 0U; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    MINIKV_CHECK(db->runtime_stats().background_flush_count >= 1U);
    MINIKV_CHECK(db->sstable_count() >= 1U);

    std::string value;
    MINIKV_CHECK(db->Get("big", &value).ok() && value.size() == 256U);
    MINIKV_CHECK(db->Get("foreground", &value).ok() && value == "continues");
    MINIKV_CHECK(db->Close().ok());
    db.reset();
    std::filesystem::remove_all(dir);
    return EXIT_SUCCESS;
}
