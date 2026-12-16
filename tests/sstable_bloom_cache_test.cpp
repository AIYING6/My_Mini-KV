#include <cstdint>
#include <cstdlib>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "minikv/bloom_filter.h"
#include "minikv/sstable.h"
#include "test_support.h"

int main() {
    const auto directory = MakeTempDir("sst_bc");
    const auto path = (directory / "000001.sst").string();

    std::vector<std::pair<std::string, minikv::MemEntry>> entries;
    for (int i = 0; i < 100; ++i) {
        entries.push_back({"key-" + std::to_string(1000 + i),
                           {static_cast<std::uint64_t>(i + 1), false,
                            "v" + std::to_string(i)}});
    }

    minikv::SSTableMeta meta;
    MINIKV_CHECK(minikv::BuildSSTableAtomic(path, 1, entries, {512, 4, 10}, &meta).ok());

    std::vector<std::string> keys;
    keys.reserve(entries.size());
    for (const auto& entry : entries) {
        keys.push_back(entry.first);
    }
    MINIKV_CHECK(minikv::WriteBloomFileAtomic(path + ".bloom", keys, 10).ok());

    auto cache = std::make_shared<minikv::BlockCache>(65536);
    std::shared_ptr<minikv::SSTableReader> reader;
    MINIKV_CHECK(minikv::SSTableReader::Open(path, 1, &reader, cache).ok());

    minikv::Status status;
    auto result = reader->Get("key-1050", &status);
    MINIKV_CHECK(status.ok() && result.found);
    const auto before = cache->stats();
    result = reader->Get("key-1050", &status);
    MINIKV_CHECK(status.ok() && result.found);
    const auto after = cache->stats();
    MINIKV_CHECK(after.hits > before.hits);
    return EXIT_SUCCESS;
}
