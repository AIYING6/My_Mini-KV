#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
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

#include <rocksdb/cache.h>
#include <rocksdb/db.h>
#include <rocksdb/filter_policy.h>
#include <rocksdb/options.h>
#include <rocksdb/table.h>
#include <rocksdb/version.h>

namespace {

using Clock = std::chrono::steady_clock;

std::uint64_t SplitMix64(std::uint64_t value) {
    value += 0x9e3779b97f4a7c15ULL;
    value = (value ^ (value >> 30U)) * 0xbf58476d1ce4e5b9ULL;
    value = (value ^ (value >> 27U)) * 0x94d049bb133111ebULL;
    return value ^ (value >> 31U);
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
    const auto index =
        static_cast<std::size_t>(quantile * static_cast<double>(values.size() - 1U));
    return values[index];
}

struct Config {
    std::string directory;
    std::string workload;
    std::uint64_t operations{10000U};
    std::uint64_t keys{10000U};
    std::size_t value_bytes{128U};
    int threads{1};
    bool sync{false};
};

Config Parse(int argc, char** argv) {
    if (argc < 3 || argc > 8) {
        throw std::invalid_argument(
            "usage: rocksdb-workload-benchmark <db-dir> "
            "<fillseq|fillrandom|readrandom|overwrite|scan> [operations=10000] "
            "[keys=10000] [value_bytes=128] [threads=1] [sync=0|1]");
    }

    Config config;
    config.directory = argv[1];
    config.workload = argv[2];
    if (argc >= 4) {
        config.operations = std::stoull(argv[3]);
    }
    if (argc >= 5) {
        config.keys = std::stoull(argv[4]);
    }
    if (argc >= 6) {
        config.value_bytes = static_cast<std::size_t>(std::stoull(argv[5]));
    }
    if (argc >= 7) {
        config.threads = std::stoi(argv[6]);
    }
    if (argc >= 8) {
        config.sync = std::stoi(argv[7]) != 0;
    }

    const std::vector<std::string> allowed{
        "fillseq", "fillrandom", "readrandom", "overwrite", "scan"};
    if (config.operations == 0U || config.keys == 0U || config.value_bytes == 0U ||
        config.threads <= 0 ||
        std::find(allowed.begin(), allowed.end(), config.workload) == allowed.end()) {
        throw std::invalid_argument("invalid benchmark arguments");
    }
    return config;
}

void Check(const rocksdb::Status& status, const char* operation) {
    if (!status.ok()) {
        throw std::runtime_error(std::string(operation) + ": " + status.ToString());
    }
}

void FlushAndWait(rocksdb::DB* db, const char* operation) {
    rocksdb::FlushOptions options;
    options.wait = true;
    Check(db->Flush(options), operation);
}

void Prefill(rocksdb::DB* db, const Config& config) {
    rocksdb::WriteOptions write_options;
    write_options.sync = config.sync;
    const std::string value(config.value_bytes, 'p');
    for (std::uint64_t index = 0U; index < config.keys; ++index) {
        Check(db->Put(write_options, KeyFor(index, false), value), "prefill Put");
    }
    FlushAndWait(db, "prefill Flush");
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

rocksdb::Status ExecuteOperation(rocksdb::DB* db, const Config& config,
                                 std::uint64_t index, const std::string& write_value,
                                 const rocksdb::ReadOptions& read_options,
                                 const rocksdb::WriteOptions& write_options) {
    if (config.workload == "fillseq") {
        return db->Put(write_options, KeyFor(index, false), write_value);
    }
    if (config.workload == "fillrandom") {
        return db->Put(write_options, KeyFor(index, true), write_value);
    }

    const auto key_index = SplitMix64(index + 20260911ULL) % config.keys;
    if (config.workload == "readrandom") {
        std::string value;
        return db->Get(read_options, KeyFor(key_index, false), &value);
    }
    if (config.workload == "overwrite") {
        return db->Put(write_options, KeyFor(key_index, false), write_value);
    }

    std::unique_ptr<rocksdb::Iterator> iterator(db->NewIterator(read_options));
    iterator->Seek(KeyFor(key_index, false));
    std::size_t count = 0U;
    for (; iterator->Valid() && count < 16U; ++count, iterator->Next()) {
    }
    return iterator->status();
}

}  // namespace

int main(int argc, char** argv) {
    try {
        const Config config = Parse(argc, argv);
        std::error_code error;
        std::filesystem::remove_all(config.directory, error);

        rocksdb::Options options;
        options.create_if_missing = true;
        options.compression = rocksdb::kNoCompression;
        options.write_buffer_size = 64U * 1024U * 1024U;
        options.max_write_buffer_number = 2;

        rocksdb::BlockBasedTableOptions table_options;
        table_options.block_cache = rocksdb::NewLRUCache(64U * 1024U * 1024U, 4);
        table_options.filter_policy.reset(rocksdb::NewBloomFilterPolicy(10, false));
        options.table_factory.reset(rocksdb::NewBlockBasedTableFactory(table_options));

        rocksdb::DB* raw = nullptr;
        Check(rocksdb::DB::Open(options, config.directory, &raw), "DB::Open");
        std::unique_ptr<rocksdb::DB> db(raw);

        const bool needs_prefill = config.workload == "readrandom" ||
                                   config.workload == "overwrite" ||
                                   config.workload == "scan";
        if (needs_prefill) {
            Prefill(db.get(), config);
        }

        std::atomic<int> ready{0};
        std::atomic<bool> start{false};
        std::atomic<std::uint64_t> failures{0U};
        std::vector<std::vector<std::uint64_t>> latency(
            static_cast<std::size_t>(config.threads));
        std::vector<std::thread> workers;
        workers.reserve(static_cast<std::size_t>(config.threads));
        const std::string write_value(config.value_bytes, 'v');

        for (int thread_index = 0; thread_index < config.threads; ++thread_index) {
            workers.emplace_back([&, thread_index] {
                auto& samples = latency[static_cast<std::size_t>(thread_index)];
                const auto begin = config.operations * static_cast<std::uint64_t>(thread_index) /
                                   static_cast<std::uint64_t>(config.threads);
                const auto end = config.operations *
                                 static_cast<std::uint64_t>(thread_index + 1) /
                                 static_cast<std::uint64_t>(config.threads);
                samples.reserve(static_cast<std::size_t>(end - begin));

                rocksdb::ReadOptions read_options;
                rocksdb::WriteOptions write_options;
                write_options.sync = config.sync;
                ready.fetch_add(1, std::memory_order_release);
                while (!start.load(std::memory_order_acquire)) {
                    std::this_thread::yield();
                }

                for (std::uint64_t index = begin; index < end; ++index) {
                    const auto started = Clock::now();
                    const rocksdb::Status status =
                        ExecuteOperation(db.get(), config, index, write_value, read_options,
                                         write_options);
                    const auto stopped = Clock::now();
                    if (!status.ok()) {
                        failures.fetch_add(1U, std::memory_order_relaxed);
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

        // Match MiniKV's reporting contract: request-path latency/throughput excludes the
        // final materialization flush, while physical-size accounting observes a fully
        // flushed database image.
        FlushAndWait(db.get(), "post-benchmark Flush");
        const std::uint64_t sstable_bytes = BytesWithExtension(config.directory, ".sst");
        const std::uint64_t database_bytes = BytesWithExtension(config.directory, "");
        const double seconds = std::chrono::duration<double>(wall_end - wall_begin).count();

        std::cout << std::fixed << std::setprecision(2)
                  << "engine=rocksdb\n"
                  << "rocksdb_version=" << rocksdb::GetRocksVersionAsString() << '\n'
                  << "workload=" << config.workload << '\n'
                  << "operations=" << all.size() << '\n'
                  << "keys=" << config.keys << '\n'
                  << "value_bytes=" << config.value_bytes << '\n'
                  << "threads=" << config.threads << '\n'
                  << "sync=" << (config.sync ? 1 : 0) << '\n'
                  << "seed=20260911\n"
                  << "elapsed_seconds=" << seconds << '\n'
                  << "throughput_ops_s=" << (static_cast<double>(all.size()) / seconds) << '\n'
                  << "latency_p50_us=" << Percentile(all, 0.50) << '\n'
                  << "latency_p95_us=" << Percentile(all, 0.95) << '\n'
                  << "latency_p99_us=" << Percentile(all, 0.99) << '\n'
                  << "failures=" << failures.load() << '\n'
                  << "sstable_bytes=" << sstable_bytes << '\n'
                  << "database_bytes=" << database_bytes << '\n';

        db.reset();
        std::filesystem::remove_all(config.directory, error);
        return failures.load() == 0U ? EXIT_SUCCESS : EXIT_FAILURE;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
