#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "minikv/iterator.h"
#include "test_support.h"

int main() {
    namespace fs = std::filesystem;
    const auto directory = fs::temp_directory_path() / "minikv_lazy_it";
    fs::remove_all(directory);
    fs::create_directories(directory);

    std::vector<std::pair<std::string, minikv::MemEntry>> entries;
    for (int i = 0; i < 40; ++i) {
        entries.push_back({"k" + std::to_string(100 + i),
                           {static_cast<std::uint64_t>(i + 1), false,
                            std::string(80, 'v')}});
    }

    minikv::SSTableMeta meta;
    const auto path = (directory / "000001.sst").string();
    MINIKV_CHECK(minikv::BuildSSTableAtomic(path, 1, entries, {256, 4, 10}, &meta).ok());

    std::shared_ptr<minikv::SSTableReader> reader;
    MINIKV_CHECK(minikv::SSTableReader::Open(path, 1, &reader).ok());
    minikv::SSTableIterator iterator(reader);
    MINIKV_CHECK(iterator.Valid());
    MINIKV_CHECK(iterator.loaded_block_count() == 1U);
    iterator.Seek("k120");
    MINIKV_CHECK(iterator.Valid());
    MINIKV_CHECK(iterator.key() >= "k120");
    MINIKV_CHECK(iterator.loaded_block_count() == 1U);

    fs::remove_all(directory);
    return 0;
}
