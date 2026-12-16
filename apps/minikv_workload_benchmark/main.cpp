#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "minikv/db.h"

namespace {

using Clock = std::chrono::steady_clock;

std::uint64_t SplitMix64(std::uint64_t x) {
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30U)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27U)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31U);
}

std::string KeyFor(std::uint64_t index, bool randomize) {
    const auto value = randomize ? SplitMix64(index) : index;
    std::ostringstream out;
    out << 'k' << std::hex << std::setw(16) << std::setfill('0') << value;
    return out.str();
}

std::uint64_t Percentile(std::vector<std::uint64_t> values, double quantile) {
    if (values.empty()) {
        return 0U;
    }
    std::sort(values.begin(), values.end());
    const auto index = static_cast<std::size_t>(quantile * static_cast<double>(values.size() - 1U));
    return values[index];
}

struct Config {
    std::string directory;
    std::string workload;
    std::uint64_t operations{10000};
    std::uint64_t keys{10000};
    std::size_t value_bytes{128};
    int threads{1};
    bool sync{false};
    minikv::CompressionType compression{minikv::CompressionType::kNone};
    int zstd_level{3};
    std::uint64_t group_commit_delay_us{200U};
    std::string value_pattern{"repeat"};
};

bool StartsWith(std::string_view value, std::string_view prefix) {
    return value.size() >= prefix.size() && value.substr(0U, prefix.size()) == prefix;
}

Config Parse(int argc, char** argv) {
    if (argc < 3) {
        throw std::invalid_argument(
            "usage: minikv-workload-benchmark <db-dir> "
            "<fillseq|fillrandom|readrandom|overwrite|scan> [operations=10000] "
            "[keys=10000] [value_bytes=128] [threads=1] [sync=0|1] "
            "[--compression=none|zstd] [--zstd-level=3] "
            "[--group-commit-delay-us=200] "
            "[--value-pattern=repeat|pseudo-random]");
    }

    Config config;
    config.directory = argv[1];
    config.workload = argv[2];

    int argument = 3;
    auto parse_positional = [&](auto&& assign) {
        if (argument < argc && !StartsWith(argv[argument], "--")) {
            assign(argv[argument]);
            ++argument;
        }
    };
    parse_positional([&](const char* value) { config.operations = std::stoull(value); });
    parse_positional([&](const char* value) { config.keys = std::stoull(value); });
    parse_positional([&](const char* value) {
        config.value_bytes = static_cast<std::size_t>(std::stoull(value));
    });
    parse_positional([&](const char* value) { config.threads = std::stoi(value); });
    parse_positional([&](const char* value) { config.sync = std::stoi(value) != 0; });

    for (; argument < argc; ++argument) {
        const std::string_view flag = argv[argument];
        if (StartsWith(flag, "--compression=")) {
            const auto value = flag.substr(std::string_view("--compression=").size());
            if (value == "none") {
                config.compression = minikv::CompressionType::kNone;
            } else if (value == "zstd") {
                config.compression = minikv::CompressionType::kZstd;
            } else {
                throw std::invalid_argument("compression must be none or zstd");
            }
        } else if (StartsWith(flag, "--zstd-level=")) {
            config.zstd_level = std::stoi(std::string(
                flag.substr(std::string_view("--zstd-level=").size())));
        } else if (StartsWith(flag, "--group-commit-delay-us=")) {
            config.group_commit_delay_us = std::stoull(std::string(
                flag.substr(std::string_view("--group-commit-delay-us=").size())));
        } else if (StartsWith(flag, "--value-pattern=")) {
            config.value_pattern = std::string(
                flag.substr(std::string_view("--value-pattern=").size()));
        } else {
            throw std::invalid_argument("unknown benchmark option: " + std::string(flag));
        }
    }

    const std::vector<std::string> allowed{
        "fillseq", "fillrandom", "readrandom", "overwrite", "scan"};
    if (config.operations == 0U || config.keys == 0U || config.value_bytes == 0U ||
        config.threads <= 0 ||
        std::find(allowed.begin(), allowed.end(), config.workload) == allowed.end()) {
        throw std::invalid_argument("invalid benchmark arguments");
    }
    if (config.value_pattern != "repeat" && config.value_pattern != "pseudo-random") {
        throw std::invalid_argument("value pattern must be repeat or pseudo-random");
    }
    return config;
}

void Check(const minikv::Status& status, const char* operation) {
    if (!status.ok()) {
        throw std::runtime_error(std::string(operation) + ": " + status.ToString());
    }
}

std::string ValueFor(std::uint64_t index, const Config& config, char repeated) {
    if (config.value_pattern == "repeat") {
        return std::string(config.value_bytes, repeated);
    }

    std::string value(config.value_bytes, '\0');
    std::uint64_t state = SplitMix64(index ^ 0xd6e8feb86659fd93ULL);
    for (std::size_t offset = 0U; offset < value.size(); ++offset) {
        if ((offset % 8U) == 0U) {
            state = SplitMix64(state + static_cast<std::uint64_t>(offset));
        }
        const unsigned shift = static_cast<unsigned>((offset % 8U) * 8U);
        value[offset] = static_cast<char>((state >> shift) & 0xffU);
    }
    return value;
}

void Prefill(minikv::DB* db, const Config& config) {
    for (std::uint64_t i = 0; i < config.keys; ++i) {
        Check(db->Put(KeyFor(i, false), ValueFor(i, config, 'p')), "prefill Put");
    }
    Check(db->Flush(), "prefill Flush");
}

minikv::Status ExecuteOperation(minikv::DB* db, const Config& config, std::uint64_t i,
                                const std::string& write_value) {
    if (config.workload == "fillseq") {
        return db->Put(KeyFor(i, false), write_value);
    }
    if (config.workload == "fillrandom") {
        return db->Put(KeyFor(i, true), write_value);
    }

    const auto index = SplitMix64(i + 20260911ULL) % config.keys;
    if (config.workload == "readrandom") {
        std::string value;
        return db->Get(KeyFor(index, false), &value);
    }
    if (config.workload == "overwrite") {
        return db->Put(KeyFor(index, false), write_value);
    }

    std::vector<minikv::ScanEntry> rows;
    return db->Scan(KeyFor(index, false), "", &rows, 16U);
}

std::uint64_t BytesWithExtension(const std::filesystem::path& root,
                                 std::string_view extension) {
    std::uint64_t bytes = 0U;
    std::error_code error;
    for (std::filesystem::recursive_directory_iterator it(root, error), end;
         !error && it != end; it.increment(error)) {
        if (!it->is_regular_file(error) || error) {
            continue;
        }
        if (!extension.empty() && it->path().extension() != extension) {
            continue;
        }
        bytes += static_cast<std::uint64_t>(it->file_size(error));
        if (error) {
            error.clear();
        }
    }
    return bytes;
}

std::uint64_t TotalRegularFileBytes(const std::filesystem::path& root) {
    return BytesWithExtension(root, "");
}

const char* CompressionName(minikv::CompressionType compression) {
    return compression == minikv::CompressionType::kZstd ? "zstd" : "none";
}

}  // namespace

int main(int argc, char** argv) {
    try {
        const Config config = Parse(argc, argv);
        std::error_code ec;
        std::filesystem::remove_all(config.directory, ec);

        minikv::DBOptions options;
        options.sync_mode = config.sync ? minikv::SyncMode::kAlways : minikv::SyncMode::kNever;
        options.memtable_flush_bytes = 64U * 1024U * 1024U;
        options.l0_compaction_trigger = 1000U;
        options.block_cache_bytes = 64U * 1024U * 1024U;
        options.block_cache_shards = 16U;
        options.sstable_compression = config.compression;
        options.sstable_zstd_level = config.zstd_level;
        options.group_commit_delay_us = config.group_commit_delay_us;

        std::unique_ptr<minikv::DB> db;
        Check(minikv::DB::Open(options, config.directory, &db), "DB::Open");

        const bool needs_prefill = config.workload == "readrandom" ||
                                   config.workload == "overwrite" || config.workload == "scan";
        if (needs_prefill) {
            Prefill(db.get(), config);
        }

        std::atomic<int> ready{0};
        std::atomic<bool> start{false};
        std::atomic<std::uint64_t> failures{0};
        std::vector<std::vector<std::uint64_t>> latency(
            static_cast<std::size_t>(config.threads));
        std::vector<std::thread> workers;
        workers.reserve(static_cast<std::size_t>(config.threads));

        for (int thread_index = 0; thread_index < config.threads; ++thread_index) {
            workers.emplace_back([&, thread_index] {
                auto& samples = latency[static_cast<std::size_t>(thread_index)];
                const auto begin = config.operations * static_cast<std::uint64_t>(thread_index) /
                                   static_cast<std::uint64_t>(config.threads);
                const auto end = config.operations *
                                 static_cast<std::uint64_t>(thread_index + 1) /
                                 static_cast<std::uint64_t>(config.threads);
                samples.reserve(static_cast<std::size_t>(end - begin));
                ready.fetch_add(1, std::memory_order_release);
                while (!start.load(std::memory_order_acquire)) {
                    std::this_thread::yield();
                }

                for (std::uint64_t i = begin; i < end; ++i) {
                    std::string write_value;
                    if (config.workload == "fillseq" || config.workload == "fillrandom" ||
                        config.workload == "overwrite") {
                        write_value = ValueFor(i, config, 'v');
                    }
                    const auto started = Clock::now();
                    const minikv::Status status =
                        ExecuteOperation(db.get(), config, i, write_value);
                    const auto stopped = Clock::now();
                    if (!status.ok()) {
                        failures.fetch_add(1, std::memory_order_relaxed);
                    }
                    samples.push_back(static_cast<std::uint64_t>(
                        std::chrono::duration_cast<std::chrono::microseconds>(stopped - started)
                            .count()));
                }
            });
        }

        while (ready.load(std::memory_order_acquire) != config.threads) {
            std::this_thread::yield();
        }
        const auto wall_begin = Clock::now();
        start.store(true, std::memory_order_release);
        for (auto& worker : workers) {
            worker.join();
        }
        const auto wall_end = Clock::now();

        std::vector<std::uint64_t> all;
        all.reserve(static_cast<std::size_t>(config.operations));
        for (const auto& local : latency) {
            all.insert(all.end(), local.begin(), local.end());
        }

        // Keep request-path timing separate from SSTable materialization. Compression
        // happens while flushing blocks, so report Flush and end-to-end time explicitly
        // instead of attributing its CPU cost to Put latency.
        const auto flush_begin = Clock::now();
        Check(db->Flush(), "post-benchmark Flush");
        const auto flush_end = Clock::now();
        const std::uint64_t sstable_bytes = BytesWithExtension(config.directory, ".sst");
        const std::uint64_t database_bytes = TotalRegularFileBytes(config.directory);

        const double seconds = std::chrono::duration<double>(wall_end - wall_begin).count();
        const double flush_seconds =
            std::chrono::duration<double>(flush_end - flush_begin).count();
        const double end_to_end_seconds = seconds + flush_seconds;
        const auto cache = db->block_cache_stats();
        std::cout << std::fixed << std::setprecision(6)
                  << "engine=minikv\n"
                  << "workload=" << config.workload << '\n'
                  << "operations=" << all.size() << '\n'
                  << "keys=" << config.keys << '\n'
                  << "value_bytes=" << config.value_bytes << '\n'
                  << "value_pattern=" << config.value_pattern << '\n'
                  << "threads=" << config.threads << '\n'
                  << "sync=" << (config.sync ? 1 : 0) << '\n'
                  << "compression=" << CompressionName(config.compression) << '\n'
                  << "zstd_level=" << config.zstd_level << '\n'
                  << "group_commit_delay_us=" << config.group_commit_delay_us << '\n'
                  << "seed=20260911\n"
                  << "elapsed_seconds=" << seconds << '\n'
                  << "throughput_ops_s=" << (static_cast<double>(all.size()) / seconds) << '\n'
                  << "flush_seconds=" << flush_seconds << '\n'
                  << "end_to_end_seconds=" << end_to_end_seconds << '\n'
                  << "end_to_end_ops_s="
                  << (static_cast<double>(all.size()) / end_to_end_seconds) << '\n'
                  << "latency_p50_us=" << Percentile(all, 0.50) << '\n'
                  << "latency_p95_us=" << Percentile(all, 0.95) << '\n'
                  << "latency_p99_us=" << Percentile(all, 0.99) << '\n'
                  << "failures=" << failures.load() << '\n'
                  << "cache_hits=" << cache.hits << '\n'
                  << "cache_misses=" << cache.misses << '\n'
                  << "sstable_bytes=" << sstable_bytes << '\n'
                  << "database_bytes=" << database_bytes << '\n';

        Check(db->Close(), "DB::Close");
        std::filesystem::remove_all(config.directory, ec);
        return failures.load() == 0U ? EXIT_SUCCESS : EXIT_FAILURE;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
