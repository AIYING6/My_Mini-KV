#include <algorithm>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "minikv/db.h"

namespace {

double Percentile(std::vector<double> values, double quantile) {
    if (values.empty()) return 0.0;
    std::sort(values.begin(), values.end());
    const std::size_t index = static_cast<std::size_t>(
        quantile * static_cast<double>(values.size() - 1U));
    return values[index];
}

}  // namespace

int main(int argc, char** argv) {
    const std::size_t operations = argc > 1 ? std::stoull(argv[1]) : 5000U;
    const auto directory =
        std::filesystem::temp_directory_path() / "minikv_benchmark";
    std::filesystem::remove_all(directory);

    minikv::DBOptions options;
    options.sync_mode = minikv::SyncMode::kNever;
    options.memtable_flush_bytes = 1U << 20U;

    std::unique_ptr<minikv::DB> db;
    auto status = minikv::DB::Open(options, directory.string(), &db);
    if (!status.ok()) {
        std::cerr << status.ToString() << '\n';
        return 1;
    }

    std::vector<double> put_us;
    put_us.reserve(operations);
    const auto wall_begin = std::chrono::steady_clock::now();
    for (std::size_t index = 0; index < operations; ++index) {
        const auto begin = std::chrono::steady_clock::now();
        status = db->Put("k" + std::to_string(index), std::string(128U, 'v'));
        const auto end = std::chrono::steady_clock::now();
        if (!status.ok()) return 2;
        put_us.push_back(
            std::chrono::duration<double, std::micro>(end - begin).count());
    }
    const auto wall_end = std::chrono::steady_clock::now();

    std::vector<double> get_us;
    get_us.reserve(operations);
    std::string value;
    for (std::size_t index = 0; index < operations; ++index) {
        const auto begin = std::chrono::steady_clock::now();
        status = db->Get("k" + std::to_string(index), &value);
        const auto end = std::chrono::steady_clock::now();
        if (!status.ok()) return 3;
        get_us.push_back(
            std::chrono::duration<double, std::micro>(end - begin).count());
    }

    const double seconds =
        std::chrono::duration<double>(wall_end - wall_begin).count();
    std::cout << "dataset=sequential\n"
              << "ops=" << operations << '\n'
              << "value_bytes=128\n"
              << "put_throughput_ops_s="
              << static_cast<double>(operations) / seconds << '\n'
              << "put_p50_us=" << Percentile(put_us, 0.50) << '\n'
              << "put_p95_us=" << Percentile(put_us, 0.95) << '\n'
              << "put_p99_us=" << Percentile(put_us, 0.99) << '\n'
              << "get_p50_us=" << Percentile(get_us, 0.50) << '\n'
              << "get_p95_us=" << Percentile(get_us, 0.95) << '\n'
              << "get_p99_us=" << Percentile(get_us, 0.99) << '\n';

    const auto cache = db->block_cache_stats();
    std::cout << "cache_hits=" << cache.hits << '\n'
              << "cache_misses=" << cache.misses << '\n';

    (void)db->Close();
    std::filesystem::remove_all(directory);
    return 0;
}
