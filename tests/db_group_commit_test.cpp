#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "minikv/db.h"
#include "test_support.h"

int main() {
    const auto dir = MakeTempDir("db_group_commit");
    minikv::DBOptions options;
    options.memtable_flush_bytes = 16U * 1024U * 1024U;
    options.group_commit_max_writers = 64U;
    options.group_commit_max_bytes = 4U * 1024U * 1024U;
    options.group_commit_delay_us = 20'000U;
    options.sync_mode = minikv::SyncMode::kAlways;

    std::unique_ptr<minikv::DB> db;
    MINIKV_CHECK(minikv::DB::Open(options, dir.string(), &db).ok());

    constexpr int kWriters = 16;
    std::atomic<int> ready{0};
    std::atomic<bool> start{false};
    std::atomic<int> failures{0};
    std::vector<std::thread> threads;
    threads.reserve(kWriters);
    for (int i = 0; i < kWriters; ++i) {
        threads.emplace_back([&, i] {
            ready.fetch_add(1, std::memory_order_release);
            while (!start.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            if (!db->Put("k" + std::to_string(i), "v" + std::to_string(i)).ok()) {
                failures.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }
    while (ready.load(std::memory_order_acquire) != kWriters) {
        std::this_thread::yield();
    }
    start.store(true, std::memory_order_release);
    for (auto& thread : threads) {
        thread.join();
    }
    MINIKV_CHECK(failures.load() == 0);

    const auto stats = db->runtime_stats();
    MINIKV_CHECK(stats.writer_count == kWriters);
    MINIKV_CHECK(stats.group_commit_count >= 1U);
    MINIKV_CHECK(stats.group_commit_count < kWriters);
    MINIKV_CHECK(stats.wal_sync_count == stats.group_commit_count);
    MINIKV_CHECK(stats.max_group_writers >= 2U);
    MINIKV_CHECK(db->last_sequence() == kWriters);
    MINIKV_CHECK(db->Close().ok());
    db.reset();

    // 验证 Group Commit 的一个 WAL record 恢复后所有 Writer 数据仍在。
    MINIKV_CHECK(minikv::DB::Open(options, dir.string(), &db).ok());
    for (int i = 0; i < kWriters; ++i) {
        std::string value;
        MINIKV_CHECK(db->Get("k" + std::to_string(i), &value).ok());
        MINIKV_CHECK(value == "v" + std::to_string(i));
    }
    MINIKV_CHECK(db->Close().ok());
    db.reset();
    std::filesystem::remove_all(dir);
    return EXIT_SUCCESS;
}
