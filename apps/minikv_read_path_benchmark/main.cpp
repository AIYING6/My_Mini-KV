#include <chrono>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "minikv/db.h"

static std::string Key(std::size_t table, std::size_t slot) {
    std::ostringstream out;
    out << 't' << std::setw(6) << std::setfill('0') << table
        << ":k" << std::setw(4) << std::setfill('0') << slot;
    return out.str();
}

int main(int argc, char** argv) {
    const std::size_t table_count = argc > 1 ? std::stoull(argv[1]) : 100U;
    const std::size_t keys_per_table = argc > 2 ? std::stoull(argv[2]) : 8U;
    const std::size_t reads = argc > 3 ? std::stoull(argv[3]) : 200000U;
    const std::filesystem::path dir = argc > 4 ? argv[4] : "/tmp/minikv_read_path_bench";
    std::filesystem::remove_all(dir);

    minikv::DBOptions options;
    options.sync_mode = minikv::SyncMode::kNever;
    options.group_commit_delay_us = 0U;
    options.l0_compaction_trigger = 1U;
    options.level1_target_bytes = 1ULL << 50U;  // keep generated files in L1
    options.level_size_multiplier = 10U;
    options.memtable_flush_bytes = 64ULL * 1024ULL * 1024ULL;
    options.block_cache_bytes = 128ULL * 1024ULL * 1024ULL;

    std::unique_ptr<minikv::DB> db;
    auto status = minikv::DB::Open(options, dir.string(), &db);
    if (!status.ok()) {
        std::cerr << status.ToString() << '\n';
        return 1;
    }

    for (std::size_t table = 0; table < table_count; ++table) {
        for (std::size_t slot = 0; slot < keys_per_table; ++slot) {
            status = db->Put(Key(table, slot), std::string(64U, 'v'));
            if (!status.ok()) {
                std::cerr << status.ToString() << '\n';
                return 2;
            }
        }
        status = db->Flush();
        if (!status.ok()) {
            std::cerr << status.ToString() << '\n';
            return 3;
        }
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (db->level_file_count(0U) != 0U && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if (db->level_file_count(0U) != 0U) {
            std::cerr << "compaction did not drain L0 at table " << table << '\n';
            return 4;
        }
    }

    std::cout << "l1_files=" << db->level_file_count(1U) << '\n';
    if (db->level_file_count(1U) < table_count) {
        std::cerr << "expected at least " << table_count << " L1 files\n";
        return 5;
    }

    std::mt19937_64 rng(20260910ULL);
    std::uniform_int_distribution<std::size_t> table_dist(0U, table_count - 1U);
    std::uniform_int_distribution<std::size_t> slot_dist(0U, keys_per_table - 1U);
    std::vector<std::string> query_keys;
    query_keys.reserve(reads + 5000U);
    for (std::size_t i = 0; i < reads + 5000U; ++i) {
        query_keys.push_back(Key(table_dist(rng), slot_dist(rng)));
    }

    std::string value;
    for (std::size_t i = 0; i < 5000U; ++i) {
        status = db->Get(query_keys[i], &value);
        if (!status.ok()) return 6;
    }

    const auto begin = std::chrono::steady_clock::now();
    for (std::size_t i = 0; i < reads; ++i) {
        status = db->Get(query_keys[i + 5000U], &value);
        if (!status.ok() || value.size() != 64U) {
            std::cerr << "read failed at " << i << '\n';
            return 7;
        }
    }
    const auto end = std::chrono::steady_clock::now();
    const double seconds = std::chrono::duration<double>(end - begin).count();
    std::cout << std::fixed << std::setprecision(2)
              << "tables=" << table_count << '\n'
              << "keys_per_table=" << keys_per_table << '\n'
              << "reads=" << reads << '\n'
              << "elapsed_s=" << seconds << '\n'
              << "read_ops_s=" << static_cast<double>(reads) / seconds << '\n'
              << "avg_us=" << seconds * 1.0e6 / static_cast<double>(reads) << '\n';

    status = db->Close();
    if (!status.ok()) {
        std::cerr << status.ToString() << '\n';
        return 8;
    }
    std::filesystem::remove_all(dir);
    return 0;
}
