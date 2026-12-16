#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "minikv/db.h"

namespace {

std::uint64_t SplitMix64(std::uint64_t x) {
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30U)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27U)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31U);
}

std::string Key(std::uint64_t index) {
    return "soak-key-" + std::to_string(index);
}

void Check(const minikv::Status& status, const char* operation) {
    if (!status.ok()) {
        throw std::runtime_error(std::string(operation) + ": " + status.ToString());
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        const std::string directory =
            argc >= 2 ? argv[1]
                      : (std::filesystem::temp_directory_path() / "minikv_soak").string();
        const int seconds = argc >= 3 ? std::stoi(argv[2]) : 60;
        const std::uint64_t keyspace = argc >= 4 ? std::stoull(argv[3]) : 5000U;
        const int readers = argc >= 5 ? std::stoi(argv[4]) : 4;
        const bool sync = argc >= 6 ? std::stoi(argv[5]) != 0 : false;
        if (seconds <= 0 || keyspace == 0U || readers <= 0) {
            throw std::invalid_argument("seconds/keyspace/readers must be positive");
        }

        std::error_code ec;
        std::filesystem::remove_all(directory, ec);

        minikv::DBOptions options;
        options.sync_mode = sync ? minikv::SyncMode::kAlways : minikv::SyncMode::kNever;
        options.memtable_flush_bytes = 1U * 1024U * 1024U;
        options.l0_compaction_trigger = 4U;
        options.block_cache_bytes = 32U * 1024U * 1024U;
        options.block_cache_shards = 16U;

        std::unique_ptr<minikv::DB> db;
        Check(minikv::DB::Open(options, directory, &db), "Open");

        std::vector<std::string> expected(static_cast<std::size_t>(keyspace), "initial");
        for (std::uint64_t i = 0; i < keyspace; ++i) {
            Check(db->Put(Key(i), "initial"), "prefill");
        }
        Check(db->Flush(), "prefill Flush");

        std::atomic<bool> stop{false};
        std::atomic<std::uint64_t> reads{0};
        std::atomic<std::uint64_t> writes{0};
        std::atomic<std::uint64_t> failures{0};

        std::thread writer([&] {
            std::uint64_t sequence = 0;
            while (!stop.load(std::memory_order_relaxed)) {
                const auto index = SplitMix64(sequence + 20260911ULL) % keyspace;
                std::string value(
                    512U, static_cast<char>('a' + static_cast<char>(sequence % 26U)));
                value += std::to_string(sequence);

                const auto status = db->Put(Key(index), value);
                if (!status.ok()) {
                    failures.fetch_add(1, std::memory_order_relaxed);
                } else {
                    expected[static_cast<std::size_t>(index)] = std::move(value);
                    writes.fetch_add(1, std::memory_order_relaxed);
                }
                ++sequence;
            }
        });

        std::vector<std::thread> reader_threads;
        reader_threads.reserve(static_cast<std::size_t>(readers));
        for (int thread_index = 0; thread_index < readers; ++thread_index) {
            reader_threads.emplace_back([&, thread_index] {
                std::uint64_t sequence = static_cast<std::uint64_t>(thread_index) * 1000003ULL;
                while (!stop.load(std::memory_order_relaxed)) {
                    const auto index = SplitMix64(sequence + 17ULL) % keyspace;
                    std::string value;
                    const auto status = db->Get(Key(index), &value);
                    if (!status.ok() || value.empty()) {
                        failures.fetch_add(1, std::memory_order_relaxed);
                    } else {
                        reads.fetch_add(1, std::memory_order_relaxed);
                    }
                    ++sequence;
                }
            });
        }

        const auto started = std::chrono::steady_clock::now();
        std::this_thread::sleep_for(std::chrono::seconds(seconds));
        stop.store(true, std::memory_order_relaxed);
        writer.join();
        for (auto& reader : reader_threads) {
            reader.join();
        }

        Check(db->Flush(), "final Flush");
        const auto runtime = db->runtime_stats();
        Check(db->Close(), "Close");
        db.reset();

        // Reopen the same database and compare every key against the last
        // successfully acknowledged write from the single writer.
        Check(minikv::DB::Open(options, directory, &db), "Reopen");
        std::uint64_t recovery_mismatches = 0U;
        for (std::uint64_t i = 0; i < keyspace; ++i) {
            std::string value;
            const auto status = db->Get(Key(i), &value);
            if (!status.ok() || value != expected[static_cast<std::size_t>(i)]) {
                ++recovery_mismatches;
            }
        }
        if (recovery_mismatches != 0U) {
            throw std::runtime_error("recovery reference-model mismatch count=" +
                                     std::to_string(recovery_mismatches));
        }
        Check(db->Close(), "Reclose");

        const double elapsed = std::chrono::duration<double>(
                                   std::chrono::steady_clock::now() - started)
                                   .count();
        std::cout << "MINIKV_SOAK_OK\n"
                  << "seconds=" << seconds << '\n'
                  << "readers=" << readers << '\n'
                  << "keyspace=" << keyspace << '\n'
                  << "sync=" << (sync ? 1 : 0) << '\n'
                  << "reads=" << reads.load() << '\n'
                  << "writes=" << writes.load() << '\n'
                  << "failures=" << failures.load() << '\n'
                  << "reference_model=PASS\n"
                  << "elapsed_seconds=" << elapsed << '\n'
                  << "background_flushes=" << runtime.background_flush_count << '\n'
                  << "background_compactions=" << runtime.background_compaction_count << '\n'
                  << "write_stalls=" << runtime.write_stall_count << '\n';

        std::filesystem::remove_all(directory, ec);
        return failures.load() == 0U ? EXIT_SUCCESS : EXIT_FAILURE;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
