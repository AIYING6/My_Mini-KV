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
    const auto dir = MakeTempDir("db_group_writebatch_sequence");
    minikv::DBOptions options;
    options.memtable_flush_bytes = 16U * 1024U * 1024U;
    options.group_commit_max_writers = 32U;
    options.group_commit_delay_us = 15'000U;

    std::unique_ptr<minikv::DB> db;
    MINIKV_CHECK(minikv::DB::Open(options, dir.string(), &db).ok());
    constexpr int kWriters = 8;
    std::atomic<int> ready{0};
    std::atomic<bool> start{false};
    std::atomic<int> failures{0};
    std::vector<std::thread> threads;
    for (int i = 0; i < kWriters; ++i) {
        threads.emplace_back([&, i] {
            minikv::WriteBatch batch;
            if (!batch.Put("a" + std::to_string(i), "A").ok() ||
                !batch.Put("b" + std::to_string(i), "B").ok()) {
                failures.fetch_add(1);
                return;
            }
            ready.fetch_add(1, std::memory_order_release);
            while (!start.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            if (!db->Write(batch).ok()) {
                failures.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }
    while (ready.load(std::memory_order_acquire) != kWriters) {
        std::this_thread::yield();
    }
    start.store(true, std::memory_order_release);
    for (auto& thread : threads) thread.join();

    MINIKV_CHECK(failures.load() == 0);
    MINIKV_CHECK(db->last_sequence() == 16U);
    const auto stats = db->runtime_stats();
    MINIKV_CHECK(stats.max_group_operations >= 4U);
    MINIKV_CHECK(stats.max_group_writers >= 2U);
    MINIKV_CHECK(db->Close().ok());
    db.reset();
    std::filesystem::remove_all(dir);
    return EXIT_SUCCESS;
}
