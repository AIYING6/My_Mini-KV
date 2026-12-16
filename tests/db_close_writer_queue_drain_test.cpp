#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "minikv/db.h"
#include "test_support.h"

int main() {
    const auto dir = MakeTempDir("db_close_writer_queue_drain");
    minikv::DBOptions options;
    options.memtable_flush_bytes = 16U * 1024U * 1024U;
    options.group_commit_max_writers = 64U;
    options.group_commit_delay_us = 50'000U;
    options.sync_mode = minikv::SyncMode::kAlways;

    std::unique_ptr<minikv::DB> db;
    MINIKV_CHECK(minikv::DB::Open(options, dir.string(), &db).ok());

    constexpr int kWriters = 16;
    std::atomic<int> ready{0};
    std::atomic<bool> start{false};
    std::atomic<int> failures{0};
    std::vector<std::thread> writers;
    writers.reserve(kWriters);
    for (int i = 0; i < kWriters; ++i) {
        writers.emplace_back([&, i] {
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

    // writer_count 在 Writer 成功进入队列后递增。等到 16 个 Writer 都已被接受，
    // 再调用 Close，验证 Close 不会把已经入队的 Writer 当作新请求拒绝。
    for (int i = 0; i < 2000 &&
                    db->runtime_stats().writer_count < static_cast<std::uint64_t>(kWriters);
         ++i) {
        std::this_thread::sleep_for(std::chrono::microseconds(100));
    }
    MINIKV_CHECK(db->runtime_stats().writer_count ==
                 static_cast<std::uint64_t>(kWriters));
    MINIKV_CHECK(db->Close().ok());

    for (auto& writer : writers) {
        writer.join();
    }
    MINIKV_CHECK(failures.load(std::memory_order_relaxed) == 0);
    MINIKV_CHECK(db->last_sequence() == static_cast<std::uint64_t>(kWriters));
    MINIKV_CHECK(db->Put("late", "rejected").code() == minikv::StatusCode::kShutdown);
    db.reset();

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
