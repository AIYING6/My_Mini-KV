#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>

#include <sys/wait.h>
#include <unistd.h>

#include "minikv/db.h"
#include "minikv/manifest.h"
#include "test_support.h"

int main() {
    const auto dir = MakeTempDir("db_persisted_boundary_recovery");

    const pid_t child = ::fork();
    MINIKV_CHECK(child >= 0);
    if (child == 0) {
        minikv::DBOptions options;
        options.memtable_flush_bytes = 96U;
        options.l0_compaction_trigger = 100U;
        options.group_commit_delay_us = 0U;
        options.sync_mode = minikv::SyncMode::kAlways;

        std::unique_ptr<minikv::DB> db;
        if (!minikv::DB::Open(options, dir.string(), &db).ok()) {
            ::_exit(10);
        }
        if (!db->Put("persisted", std::string(256U, 'P')).ok()) {
            ::_exit(11);
        }
        for (int i = 0; i < 500 && db->runtime_stats().background_flush_count == 0U;
             ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        if (db->runtime_stats().background_flush_count == 0U) {
            ::_exit(12);
        }

        minikv::ManifestState manifest;
        if (!minikv::Manifest::LoadOrCreate(dir.string(), &manifest).ok() ||
            manifest.last_sequence != 1U) {
            ::_exit(13);
        }

        // 这条记录只进入 WAL + 新 mutable，尚未 Flush。随后 _exit 模拟进程崩溃，
        // 故意跳过 DB 析构/Close 的 graceful drain。
        if (!db->Put("tail", "wal-only").ok() || db->last_sequence() != 2U) {
            ::_exit(14);
        }
        ::_exit(0);
    }

    int status = 0;
    MINIKV_CHECK(::waitpid(child, &status, 0) == child);
    MINIKV_CHECK(WIFEXITED(status));
    MINIKV_CHECK(WEXITSTATUS(status) == 0);

    minikv::DBOptions options;
    options.memtable_flush_bytes = 96U;
    options.l0_compaction_trigger = 100U;
    options.group_commit_delay_us = 0U;
    std::unique_ptr<minikv::DB> db;
    MINIKV_CHECK(minikv::DB::Open(options, dir.string(), &db).ok());

    // Recovery 必须跳过 WAL 中 <= Manifest persisted_sequence 的历史 record，
    // 同时重放 seq=2 的 tail。两条数据都只能出现一次，last_sequence 也必须是 2。
    std::string value;
    MINIKV_CHECK(db->Get("persisted", &value).ok());
    MINIKV_CHECK(value.size() == 256U);
    MINIKV_CHECK(db->Get("tail", &value).ok());
    MINIKV_CHECK(value == "wal-only");
    MINIKV_CHECK(db->last_sequence() == 2U);
    MINIKV_CHECK(db->Close().ok());
    db.reset();

    std::filesystem::remove_all(dir);
    return EXIT_SUCCESS;
}
