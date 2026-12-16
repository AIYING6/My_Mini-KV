#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "minikv/sstable.h"
#include "test_support.h"

int main() {
    const auto dir = MakeTempDir("sstable_roundtrip");
    const auto path = dir / "000001.sst";
    std::vector<std::pair<std::string, minikv::MemEntry>> entries;
    for (int index = 0; index < 120; ++index) {
        char key[32]{};
        std::snprintf(key, sizeof(key), "key-%04d", index);
        entries.emplace_back(key, minikv::MemEntry{
                                      static_cast<std::uint64_t>(index + 1),
                                      index == 50, "value-" + std::to_string(index)});
    }

    minikv::SSTableMeta meta;
    MINIKV_CHECK(minikv::BuildSSTableAtomic(
                     path.string(), 1U, entries,
                     minikv::SSTableOptions{512U, 4U}, &meta)
                     .ok());
    MINIKV_CHECK(meta.entry_count == entries.size());
    MINIKV_CHECK(meta.data_block_count > 1U);

    std::shared_ptr<minikv::SSTableReader> reader;
    MINIKV_CHECK(minikv::SSTableReader::Open(path.string(), 1U, &reader).ok());
    minikv::Status status;
    auto hit = reader->Get("key-0049", &status);
    MINIKV_CHECK(status.ok() && hit.found && !hit.tombstone);
    MINIKV_CHECK(hit.value == "value-49");
    auto tombstone = reader->Get("key-0050", &status);
    MINIKV_CHECK(status.ok() && tombstone.found && tombstone.tombstone);
    auto miss = reader->Get("key-9999", &status);
    MINIKV_CHECK(status.ok() && !miss.found);

    std::vector<std::pair<std::string, minikv::MemEntry>> scan;
    MINIKV_CHECK(reader->Scan("key-0010", "key-0015", &scan).ok());
    MINIKV_CHECK(scan.size() == 5U);
    MINIKV_CHECK(scan.front().first == "key-0010");
    MINIKV_CHECK(scan.back().first == "key-0014");

    std::filesystem::remove_all(dir);
    return EXIT_SUCCESS;
}
