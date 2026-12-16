#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "minikv/db.h"

int main(int argc, char** argv) {
    const std::string directory = argc >= 2 ? argv[1] : "/tmp/minikv-concurrency-demo";
    std::error_code ec;
    std::filesystem::remove_all(directory, ec);

    minikv::DBOptions options;
    options.group_commit_max_writers = 64U;
    options.group_commit_delay_us = 5'000U;
    options.memtable_flush_bytes = 2U * 1024U;
    options.l0_compaction_trigger = 3U;

    std::unique_ptr<minikv::DB> db;
    auto status = minikv::DB::Open(options, directory, &db);
    if (!status.ok()) {
        std::cerr << status.ToString() << '\n';
        return EXIT_FAILURE;
    }

    constexpr int kThreads = 12;
    constexpr int kWritesPerThread = 20;
    std::atomic<int> ready{0};
    std::atomic<bool> start{false};
    std::atomic<int> failures{0};
    std::vector<std::thread> workers;
    workers.reserve(kThreads);
    for (int t = 0; t < kThreads; ++t) {
        workers.emplace_back([&, t] {
            ready.fetch_add(1, std::memory_order_release);
            while (!start.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            for (int i = 0; i < kWritesPerThread; ++i) {
                const std::string key = "t" + std::to_string(t) + ":" + std::to_string(i);
                if (!db->Put(key, std::string(96U, static_cast<char>('A' + (t % 26)))).ok()) {
                    failures.fetch_add(1, std::memory_order_relaxed);
                    return;
                }
            }
        });
    }
    while (ready.load(std::memory_order_acquire) != kThreads) {
        std::this_thread::yield();
    }
    start.store(true, std::memory_order_release);
    for (auto& worker : workers) {
        worker.join();
    }

    if (failures.load() != 0) {
        std::cerr << "write failures=" << failures.load() << '\n';
        return EXIT_FAILURE;
    }
    status = db->Flush();
    if (!status.ok()) {
        std::cerr << status.ToString() << '\n';
        return EXIT_FAILURE;
    }

    const auto stats = db->runtime_stats();
    std::cout << "writers=" << stats.writer_count << '\n'
              << "group_commits=" << stats.group_commit_count << '\n'
              << "wal_syncs=" << stats.wal_sync_count << '\n'
              << "max_group_writers=" << stats.max_group_writers << '\n'
              << "max_group_operations=" << stats.max_group_operations << '\n'
              << "background_flushes=" << stats.background_flush_count << '\n'
              << "background_compactions=" << stats.background_compaction_count << '\n'
              << "write_stalls=" << stats.write_stall_count << '\n'
              << "write_stall_micros=" << stats.write_stall_micros << '\n'
              << "last_sequence=" << db->last_sequence() << '\n';

    status = db->Close();
    if (!status.ok()) {
        std::cerr << status.ToString() << '\n';
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
