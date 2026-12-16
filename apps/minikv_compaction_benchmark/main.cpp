#include <chrono>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>

#include "minikv/db.h"

static std::string Key(std::size_t i) {
    std::ostringstream out;
    out << 'k' << std::setw(8) << std::setfill('0') << i;
    return out.str();
}

static minikv::DBOptions Options() {
    minikv::DBOptions o;
    o.sync_mode = minikv::SyncMode::kNever;
    o.group_commit_delay_us = 0U;
    o.memtable_flush_bytes = 512ULL * 1024ULL * 1024ULL;
    o.l0_compaction_trigger = 1000U;
    o.level1_target_bytes = 1ULL << 50U;
    o.block_cache_bytes = 16ULL * 1024ULL * 1024ULL;
    return o;
}

int main(int argc, char** argv) {
    if (argc < 3) {
        std::cerr << "usage: bench <generate|compact> <dir> [keys=10000] [value_bytes=4096]\n";
        return 2;
    }
    const std::string mode = argv[1];
    const std::filesystem::path dir = argv[2];
    const std::size_t keys = argc > 3 ? std::stoull(argv[3]) : 10000U;
    const std::size_t value_bytes = argc > 4 ? std::stoull(argv[4]) : 4096U;

    if (mode == "generate") {
        std::filesystem::remove_all(dir);
        std::unique_ptr<minikv::DB> db;
        auto st = minikv::DB::Open(Options(), dir.string(), &db);
        if (!st.ok()) { std::cerr << st.ToString() << '\n'; return 3; }
        for (int round = 0; round < 2; ++round) {
            const std::string value(value_bytes, static_cast<char>('a' + round));
            for (std::size_t i = 0; i < keys; ++i) {
                st = db->Put(Key(i), value);
                if (!st.ok()) { std::cerr << st.ToString() << '\n'; return 4; }
            }
            st = db->Flush();
            if (!st.ok()) { std::cerr << st.ToString() << '\n'; return 5; }
        }
        std::cout << "l0_files=" << db->level_file_count(0U) << '\n';
        st = db->Close();
        if (!st.ok()) { std::cerr << st.ToString() << '\n'; return 6; }
        return 0;
    }

    if (mode == "compact") {
        std::unique_ptr<minikv::DB> db;
        auto st = minikv::DB::Open(Options(), dir.string(), &db);
        if (!st.ok()) { std::cerr << st.ToString() << '\n'; return 7; }
        const auto begin = std::chrono::steady_clock::now();
        st = db->Compact();
        const auto end = std::chrono::steady_clock::now();
        if (!st.ok()) { std::cerr << st.ToString() << '\n'; return 8; }
        std::cout << std::fixed << std::setprecision(3)
                  << "elapsed_s=" << std::chrono::duration<double>(end - begin).count() << '\n'
                  << "l0_files=" << db->level_file_count(0U) << '\n'
                  << "l1_files=" << db->level_file_count(1U) << '\n';
        st = db->Close();
        return st.ok() ? 0 : 9;
    }
    return 10;
}
