#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "minikv/sstable.h"
#include "test_support.h"

namespace {

using Pair = std::pair<std::string, minikv::MemEntry>;

// Builds a table with a known restart layout and returns the opened reader.
// Keys are zero-padded so lexicographic order == numeric order and every
// restart boundary is predictable: with restart_interval R, keys at indices
// 0, R, 2R, ... are restart keys (stored as full keys, shared prefix 0).
// Writes the table and opens a reader. Returns EXIT_FAILURE on failure and
// leaves the built entries in *entries so tests can cross-check expectations.
int Build(std::size_t count, std::size_t restart_interval,
          std::shared_ptr<minikv::SSTableReader>* reader, std::vector<Pair>* entries) {
    namespace fs = std::filesystem;
    const auto directory = fs::temp_directory_path() / "minikv_restart_bsearch";
    fs::remove_all(directory);
    fs::create_directories(directory);

    entries->clear();
    for (std::size_t i = 0; i < count; ++i) {
        char key[32];
        std::snprintf(key, sizeof(key), "key%08zu", i);
        entries->push_back({key, {static_cast<std::uint64_t>(i + 1), i % 7U == 3U,
                                  "v" + std::to_string(i)}});
    }

    minikv::SSTableMeta meta;
    const auto path = (directory / "000001.sst").string();
    // Large block size so everything lands in ONE block and the restart
    // array is the only thing the fast path can binary-search over.
    MINIKV_CHECK(minikv::BuildSSTableAtomic(path, 1, *entries,
                                            {1U << 20, restart_interval, 10}, &meta).ok());
    MINIKV_CHECK(meta.data_block_count == 1U);

    MINIKV_CHECK(minikv::SSTableReader::Open(path, 1, reader).ok());
    return EXIT_SUCCESS;
}

int ExpectGet(const std::shared_ptr<minikv::SSTableReader>& reader, std::size_t index) {
    char key[32];
    std::snprintf(key, sizeof(key), "key%08zu", index);
    minikv::Status status;
    const auto result = reader->Get(key, &status);
    MINIKV_CHECK(status.ok());
    MINIKV_CHECK(result.found);
    MINIKV_CHECK(result.sequence == static_cast<std::uint64_t>(index + 1));
    MINIKV_CHECK(result.value == "v" + std::to_string(index));
    MINIKV_CHECK(result.tombstone == (index % 7U == 3U));
    return EXIT_SUCCESS;
}

int ExpectMiss(const std::shared_ptr<minikv::SSTableReader>& reader, const std::string& key) {
    minikv::Status status;
    const auto result = reader->Get(key, &status);
    MINIKV_CHECK(status.ok());
    MINIKV_CHECK(!result.found);
    return EXIT_SUCCESS;
}

}  // namespace

int main() {
    constexpr std::size_t kRestartInterval = 4U;
    constexpr std::size_t kCount = 200U;

    // ---- 1. Every key is reachable through the restart fast path ----
    // Covers keys that are themselves restart keys (index % 4 == 0), keys at
    // the end of an interval, and keys in the final (possibly short) interval.
    {
        std::shared_ptr<minikv::SSTableReader> reader;
        std::vector<Pair> entries;
        MINIKV_CHECK(Build(kCount, kRestartInterval, &reader, &entries) == EXIT_SUCCESS);
        for (std::size_t i = 0; i < kCount; ++i) {
            MINIKV_CHECK(ExpectGet(reader, i) == EXIT_SUCCESS);
        }
    }

    // ---- 2. Misses between keys, before the first and after the last ----
    {
        std::shared_ptr<minikv::SSTableReader> reader;
        std::vector<Pair> entries;
        MINIKV_CHECK(Build(kCount, kRestartInterval, &reader, &entries) == EXIT_SUCCESS);
        MINIKV_CHECK(ExpectMiss(reader, "") == EXIT_SUCCESS);
        MINIKV_CHECK(ExpectMiss(reader, "aaa") == EXIT_SUCCESS);
        MINIKV_CHECK(ExpectMiss(reader, "key00000000a") == EXIT_SUCCESS);  // between 0 and 1
        MINIKV_CHECK(ExpectMiss(reader, "key00000002x") == EXIT_SUCCESS);  // between 2 and 3
        MINIKV_CHECK(ExpectMiss(reader, "key00000199z") == EXIT_SUCCESS);  // after last
        MINIKV_CHECK(ExpectMiss(reader, "zzz") == EXIT_SUCCESS);
    }

    // ---- 3. Snapshot filtering inside the fast path ----
    // Sequence = index + 1, so snapshot S must see only keys with index < S.
    // Also verifies tombstone reporting for the visible version.
    {
        std::shared_ptr<minikv::SSTableReader> reader;
        std::vector<Pair> entries;
        MINIKV_CHECK(Build(kCount, kRestartInterval, &reader, &entries) == EXIT_SUCCESS);
        for (const std::size_t index : {0U, 3U, 4U, 7U, 8U, 199U}) {
            char key[32];
            std::snprintf(key, sizeof(key), "key%08zu", index);
            // Snapshot exactly at the entry's sequence: visible.
            minikv::Status status;
            auto result = reader->Get(key, index + 1U, &status);
            MINIKV_CHECK(status.ok() && result.found);
            MINIKV_CHECK(result.sequence == index + 1U);
            // Snapshot one below: invisible.
            result = reader->Get(key, index, &status);
            MINIKV_CHECK(status.ok() && !result.found);
        }
    }

    // ---- 4. Multi-version keys spanning an interval boundary ----
    // Same user key written many times produces (key ASC, seq DESC) runs; a
    // run longer than restart_interval forces the fast path to decode across
    // a restart whose key equals the target. The newest visible version must
    // still win.
    {
        namespace fs = std::filesystem;
        const auto directory = fs::temp_directory_path() / "minikv_restart_mvcc";
        fs::remove_all(directory);
        fs::create_directories(directory);

        std::vector<Pair> entries;
        for (std::uint64_t seq = 10U; seq >= 1U; --seq) {
            entries.push_back({"k", {seq, seq == 4U, "v" + std::to_string(seq)}});
        }
        entries.push_back({"m", {11U, false, "m"}});
        entries.push_back({"z", {12U, false, "z"}});

        minikv::SSTableMeta meta;
        const auto path = (directory / "000001.sst").string();
        MINIKV_CHECK(minikv::BuildSSTableAtomic(path, 1, entries, {1U << 20, 2U, 10}, &meta).ok());
        std::shared_ptr<minikv::SSTableReader> reader;
        MINIKV_CHECK(minikv::SSTableReader::Open(path, 1, &reader).ok());

        struct Case {
            std::uint64_t snapshot;
            bool found;
            bool tombstone;
            std::uint64_t sequence;
        };
        const Case cases[] = {
            {100U, true, false, 10U},  // newest
            {10U, true, false, 10U},
            {9U, true, false, 9U},
            {4U, true, true, 4U},       // tombstone version
            {3U, true, false, 3U},
            {1U, true, false, 1U},
            {0U, false, false, 0U},     // below every version
        };
        for (const auto& c : cases) {
            minikv::Status status;
            const auto result = reader->Get("k", c.snapshot, &status);
            MINIKV_CHECK(status.ok());
            MINIKV_CHECK(result.found == c.found);
            if (c.found) {
                MINIKV_CHECK(result.sequence == c.sequence);
                MINIKV_CHECK(result.tombstone == c.tombstone);
            }
        }
        // Neighbouring keys are unaffected by the long run.
        minikv::Status status;
        auto result = reader->Get("m", &status);
        MINIKV_CHECK(status.ok() && result.found && result.value == "m");
        result = reader->Get("z", &status);
        MINIKV_CHECK(status.ok() && result.found && result.value == "z");
        result = reader->Get("l", &status);
        MINIKV_CHECK(status.ok() && !result.found);

        fs::remove_all(directory);
    }

    // ---- 5. Restart interval 1: every entry is a restart ----
    {
        std::shared_ptr<minikv::SSTableReader> reader;
        std::vector<Pair> entries;
        MINIKV_CHECK(Build(50U, 1U, &reader, &entries) == EXIT_SUCCESS);
        for (std::size_t i = 0; i < 50U; ++i) {
            MINIKV_CHECK(ExpectGet(reader, i) == EXIT_SUCCESS);
        }
        MINIKV_CHECK(ExpectMiss(reader, "key00000010a") == EXIT_SUCCESS);
    }

    // ---- 6. Tiny tables: 0, 1 and 2 entries ----
    {
        std::shared_ptr<minikv::SSTableReader> reader;
        std::vector<Pair> entries;
        MINIKV_CHECK(Build(1U, kRestartInterval, &reader, &entries) == EXIT_SUCCESS);
        MINIKV_CHECK(ExpectGet(reader, 0U) == EXIT_SUCCESS);
        MINIKV_CHECK(ExpectMiss(reader, "key00000001") == EXIT_SUCCESS);

        std::shared_ptr<minikv::SSTableReader> reader2;
        MINIKV_CHECK(Build(2U, kRestartInterval, &reader2, &entries) == EXIT_SUCCESS);
        MINIKV_CHECK(ExpectGet(reader2, 0U) == EXIT_SUCCESS);
        MINIKV_CHECK(ExpectGet(reader2, 1U) == EXIT_SUCCESS);
        MINIKV_CHECK(ExpectMiss(reader2, "key00000002") == EXIT_SUCCESS);
    }

    // ---- 7. Block cache interplay: cached and uncached paths agree ----
    // Second lookup of the same key hits the cache; result must be identical.
    {
        std::shared_ptr<minikv::SSTableReader> reader;
        std::vector<Pair> entries;
        MINIKV_CHECK(Build(kCount, kRestartInterval, &reader, &entries) == EXIT_SUCCESS);
        for (std::size_t round = 0; round < 2U; ++round) {
            for (std::size_t i : {0U, 1U, 5U, 23U, 199U}) {
                MINIKV_CHECK(ExpectGet(reader, i) == EXIT_SUCCESS);
            }
        }
    }

    std::filesystem::remove_all(
        std::filesystem::temp_directory_path() / "minikv_restart_bsearch");
    return EXIT_SUCCESS;
}
