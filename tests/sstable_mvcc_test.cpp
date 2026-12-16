#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "minikv/sstable.h"
#include "test_support.h"

int main() {
    const auto dir = MakeTempDir("sstable_mvcc");
    const auto path = dir / "000001.sst";
    std::vector<std::pair<std::string, minikv::MemEntry>> entries{
        {"a", {7U, true, {}}},
        {"a", {5U, false, "a5"}},
        {"a", {1U, false, "a1"}},
        {"b", {6U, false, "b6"}},
        {"b", {2U, false, "b2"}},
        {"c", {3U, false, "c3"}},
    };

    minikv::SSTableOptions options;
    options.block_size = 256U;  // 同一 user key 仍不能被切到两个 block。
    minikv::SSTableMeta meta;
    MINIKV_CHECK(minikv::BuildSSTableAtomic(path.string(), 1U, entries, options,
                                             &meta)
                     .ok());
    MINIKV_CHECK(meta.entry_count == entries.size());

    std::shared_ptr<minikv::SSTableReader> reader;
    MINIKV_CHECK(minikv::SSTableReader::Open(path.string(), 1U, &reader).ok());
    minikv::Status status;

    auto got = reader->Get("a", &status);
    MINIKV_CHECK(status.ok() && got.found && got.tombstone && got.sequence == 7U);
    got = reader->Get("a", 6U, &status);
    MINIKV_CHECK(status.ok() && got.found && !got.tombstone && got.sequence == 5U &&
                 got.value == "a5");
    got = reader->Get("a", 4U, &status);
    MINIKV_CHECK(status.ok() && got.found && got.sequence == 1U && got.value == "a1");
    got = reader->Get("a", 0U, &status);
    MINIKV_CHECK(status.ok() && !got.found);

    std::vector<std::pair<std::string, minikv::MemEntry>> scan;
    MINIKV_CHECK(reader->Scan("", "", &scan).ok());
    MINIKV_CHECK(scan.size() == entries.size());
    MINIKV_CHECK(scan[0].first == "a" && scan[0].second.sequence == 7U);
    MINIKV_CHECK(scan[2].first == "a" && scan[2].second.sequence == 1U);

    std::filesystem::remove_all(dir);
    return EXIT_SUCCESS;
}
