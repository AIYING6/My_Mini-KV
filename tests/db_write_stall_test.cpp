#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>

#include "minikv/db.h"
#include "test_support.h"

int main() {
    const auto dir = MakeTempDir("db_write_stall");
    minikv::DBOptions options;
    options.memtable_flush_bytes = 96U;
    options.l0_compaction_trigger = 100U;
    options.group_commit_delay_us = 0U;
    options.background_test_delay_us = 180'000U;

    std::unique_ptr<minikv::DB> db;
    MINIKV_CHECK(minikv::DB::Open(options, dir.string(), &db).ok());

    // 1) M1 超阈值并旋转为 immutable；后台 Flush 故意延迟。
    MINIKV_CHECK(db->Put("m1", std::string(256U, 'A')).ok());
    MINIKV_CHECK(db->immutable_memtable_entries() >= 1U);
    // 2) 新 M2 也超阈值，但已有 immutable，提交本身仍成功，暂时不能再旋转。
    MINIKV_CHECK(db->Put("m2", std::string(256U, 'B')).ok());
    // 3) 下一批 Writer 在进入 WAL 前发现 M2 已满 + immutable 未清空，触发 Stall。
    MINIKV_CHECK(db->Put("after-stall", "ok").ok());

    const auto stats = db->runtime_stats();
    MINIKV_CHECK(stats.write_stall_count >= 1U);
    MINIKV_CHECK(stats.write_stall_micros > 0U);
    std::string value;
    MINIKV_CHECK(db->Get("after-stall", &value).ok() && value == "ok");
    MINIKV_CHECK(db->Close().ok());
    db.reset();
    std::filesystem::remove_all(dir);
    return EXIT_SUCCESS;
}
