#include <filesystem>
#include <memory>
#include <string>

#include "minikv/sstable.h"
#include "test_support.h"

int main() {
    const auto dir = MakeTempDir("sstable_builder_streaming");
    const auto table = dir / "000001.sst";

    minikv::SSTableOptions options;
    options.block_size = 256U;
    options.restart_interval = 4U;

    std::unique_ptr<minikv::SSTableBuilder> builder;
    MINIKV_CHECK(minikv::SSTableBuilder::Create(table.string(), 1U, options, &builder).ok());
    for (std::uint64_t i = 0; i < 100U; ++i) {
        const std::string key = "k" + std::to_string(1000U + i);
        MINIKV_CHECK(builder->Add(key, minikv::MemEntry{i + 1U, false, std::string(64U, 'v')}).ok());
    }

    minikv::SSTableMeta meta;
    MINIKV_CHECK(builder->Finish(&meta).ok());
    MINIKV_CHECK(meta.entry_count == 100U);
    MINIKV_CHECK(meta.data_block_count > 1U);
    MINIKV_CHECK(meta.smallest_key == "k1000");
    MINIKV_CHECK(meta.largest_key == "k1099");

    std::shared_ptr<minikv::SSTableReader> reader;
    MINIKV_CHECK(minikv::SSTableReader::Open(table.string(), 1U, &reader).ok());
    minikv::Status status;
    const auto first = reader->Get("k1000", &status);
    MINIKV_CHECK(status.ok() && first.found && first.value == std::string(64U, 'v'));
    const auto middle = reader->Get("k1050", &status);
    MINIKV_CHECK(status.ok() && middle.found && middle.sequence == 51U);
    const auto last = reader->Get("k1099", &status);
    MINIKV_CHECK(status.ok() && last.found && last.sequence == 100U);

    std::filesystem::remove_all(dir);
    return 0;
}
