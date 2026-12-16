#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <memory>
#include <numeric>
#include <string>
#include <thread>
#include <vector>

#include "minikv/db.h"

namespace {

std::uint64_t Percentile(std::vector<std::uint64_t> values, double q) {
    if (values.empty()) return 0U;
    std::sort(values.begin(), values.end());
    const std::size_t index = static_cast<std::size_t>(
        q * static_cast<double>(values.size() - 1U));
    return values[index];
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2 || argc > 6) {
        std::cerr << "Usage: " << argv[0]
                  << " <db-dir> [threads=8] [writes-per-thread=100]"
                     " [max-group-writers=32] [group-delay-us=200]\n";
        return EXIT_FAILURE;
    }

    const std::string directory = argv[1];
    const int threads = argc >= 3 ? std::stoi(argv[2]) : 8;
    const int writes_per_thread = argc >= 4 ? std::stoi(argv[3]) : 100;
    const std::size_t max_group =
        argc >= 5 ? static_cast<std::size_t>(std::stoull(argv[4])) : 32U;
    const std::uint64_t delay_us =
        argc >= 6 ? static_cast<std::uint64_t>(std::stoull(argv[5])) : 200U;
    if (threads <= 0 || writes_per_thread <= 0 || max_group == 0U) {
        std::cerr << "threads/writes/max-group must be greater than 0\n";
        return EXIT_FAILURE;
    }

    std::error_code ec;
    std::filesystem::remove_all(directory, ec);
    minikv::DBOptions options;
    options.memtable_flush_bytes = 64U * 1024U * 1024U;  // Isolate the effect of the Group Commit window.
    options.l0_compaction_trigger = 1000U;
    options.group_commit_max_writers = max_group;
    options.group_commit_max_bytes = 8U * 1024U * 1024U;
    options.group_commit_delay_us = delay_us;
    options.sync_mode = minikv::SyncMode::kAlways;

    std::unique_ptr<minikv::DB> db;
    auto status = minikv::DB::Open(options, directory, &db);
    if (!status.ok()) {
        std::cerr << status.ToString() << '\n';
        return EXIT_FAILURE;
    }

    std::atomic<int> ready{0};
    std::atomic<bool> start{false};
    std::atomic<int> failures{0};
    std::vector<std::vector<std::uint64_t>> latencies(
        static_cast<std::size_t>(threads));
    std::vector<std::thread> workers;
    workers.reserve(static_cast<std::size_t>(threads));

    const auto wall_begin = std::chrono::steady_clock::now();
    for (int t = 0; t < threads; ++t) {
        workers.emplace_back([&, t] {
            auto& local = latencies[static_cast<std::size_t>(t)];
            local.reserve(static_cast<std::size_t>(writes_per_thread));
            ready.fetch_add(1, std::memory_order_release);
            while (!start.load(std::memory_order_acquire)) std::this_thread::yield();
            for (int i = 0; i < writes_per_thread; ++i) {
                const auto begin = std::chrono::steady_clock::now();
                const auto write_status = db->Put(
                    "t" + std::to_string(t) + ":" + std::to_string(i),
                    std::string(128U, static_cast<char>('a' + (t % 26))));
                const auto end = std::chrono::steady_clock::now();
                local.push_back(static_cast<std::uint64_t>(
                    std::chrono::duration_cast<std::chrono::microseconds>(end - begin)
                        .count()));
                if (!write_status.ok()) {
                    failures.fetch_add(1, std::memory_order_relaxed);
                    return;
                }
            }
        });
    }
    while (ready.load(std::memory_order_acquire) != threads) std::this_thread::yield();
    const auto run_begin = std::chrono::steady_clock::now();
    start.store(true, std::memory_order_release);
    for (auto& worker : workers) worker.join();
    const auto run_end = std::chrono::steady_clock::now();
    (void)wall_begin;

    if (failures.load() != 0) {
        std::cerr << "write_failures=" << failures.load() << '\n';
        return EXIT_FAILURE;
    }

    std::vector<std::uint64_t> all;
    for (const auto& local : latencies) all.insert(all.end(), local.begin(), local.end());
    const double seconds = std::chrono::duration<double>(run_end - run_begin).count();
    const double ops = static_cast<double>(all.size()) / seconds;
    const auto stats = db->runtime_stats();

    std::cout << std::fixed << std::setprecision(2)
              << "threads=" << threads << '\n'
              << "writes=" << all.size() << '\n'
              << "max_group_writers_config=" << max_group << '\n'
              << "group_delay_us=" << delay_us << '\n'
              << "throughput_ops_s=" << ops << '\n'
              << "latency_p50_us=" << Percentile(all, 0.50) << '\n'
              << "latency_p95_us=" << Percentile(all, 0.95) << '\n'
              << "latency_p99_us=" << Percentile(all, 0.99) << '\n'
              << "group_commits=" << stats.group_commit_count << '\n'
              << "wal_syncs=" << stats.wal_sync_count << '\n'
              << "max_group_writers_observed=" << stats.max_group_writers << '\n'
              << "writer_count=" << stats.writer_count << '\n';

    status = db->Close();
    if (!status.ok()) {
        std::cerr << status.ToString() << '\n';
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
