#include <cstdlib>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "minikv/sstable.h"
#include "minikv/table_cache.h"
#include "test_support.h"

int main() {
    const auto dir = MakeTempDir("table_cache");
    auto block_cache = std::make_shared<minikv::BlockCache>(64U * 1024U, 1U);
    minikv::TableCache cache(2U, block_cache);

    for (std::uint64_t number = 1U; number <= 4U; ++number) {
        const auto path = dir / ("00000" + std::to_string(number) + ".sst");
        std::vector<std::pair<std::string, minikv::MemEntry>> entries{
            {"key-" + std::to_string(number),
             minikv::MemEntry{number, false, "value-" + std::to_string(number)}}};
        minikv::SSTableMeta meta;
        MINIKV_CHECK(minikv::BuildSSTableAtomic(path.string(), number, entries,
                                                minikv::SSTableOptions{}, &meta)
                         .ok());
        std::shared_ptr<minikv::SSTableReader> reader;
        MINIKV_CHECK(cache.Get(path.string(), number, &reader).ok());
        MINIKV_CHECK(reader != nullptr);
        MINIKV_CHECK(cache.size() <= 2U);
    }

    MINIKV_CHECK(cache.size() == 2U);
    cache.Erase(4U);
    MINIKV_CHECK(cache.size() == 1U);
    cache.Clear();
    MINIKV_CHECK(cache.size() == 0U);
    std::filesystem::remove_all(dir);
    return EXIT_SUCCESS;
}
