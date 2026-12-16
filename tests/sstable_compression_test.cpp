#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "minikv/sstable.h"
#include "test_support.h"

namespace {

std::vector<std::pair<std::string, minikv::MemEntry>> MakeEntries() {
    std::vector<std::pair<std::string, minikv::MemEntry>> entries;
    entries.reserve(512U);
    for (std::size_t index = 0U; index < 512U; ++index) {
        const std::string key = "key-" + std::to_string(100000U + index);
        std::string value(1024U, static_cast<char>('a' + (index % 3U)));
        value.replace(0U, key.size(), key);
        entries.emplace_back(key, minikv::MemEntry{
                                      static_cast<std::uint64_t>(index + 1U),
                                      false, std::move(value)});
    }
    return entries;
}

}  // namespace

int main() {
    const auto dir = MakeTempDir("sstable_compression");
    const auto compressed_path = dir / "compressed.sst";
    const auto plain_path = dir / "plain.sst";
    const auto entries = MakeEntries();

    minikv::SSTableOptions compressed_options;
    compressed_options.block_size = 8U * 1024U;
    compressed_options.restart_interval = 8U;
    compressed_options.compression = minikv::CompressionType::kZstd;
    compressed_options.zstd_level = 3;

    minikv::SSTableOptions plain_options = compressed_options;
    plain_options.compression = minikv::CompressionType::kNone;

    minikv::SSTableMeta compressed_meta;
    minikv::SSTableMeta plain_meta;
    MINIKV_CHECK(minikv::BuildSSTableAtomic(compressed_path.string(), 1U, entries,
                                             compressed_options,
                                             &compressed_meta)
                     .ok());
    MINIKV_CHECK(minikv::BuildSSTableAtomic(plain_path.string(), 2U, entries,
                                             plain_options, &plain_meta)
                     .ok());
    MINIKV_CHECK(compressed_meta.file_size < plain_meta.file_size / 2U);

    std::shared_ptr<minikv::SSTableReader> reader;
    MINIKV_CHECK(minikv::SSTableReader::Open(compressed_path.string(), 1U, &reader)
                     .ok());
    minikv::Status status;
    const auto hit = reader->Get("key-100123", &status);
    MINIKV_CHECK(status.ok() && hit.found && !hit.tombstone);
    MINIKV_CHECK(hit.value.size() == 1024U);
    MINIKV_CHECK(hit.value.starts_with("key-100123"));

    std::vector<std::pair<std::string, minikv::MemEntry>> scan;
    MINIKV_CHECK(reader->Scan("key-100120", "key-100130", &scan).ok());
    MINIKV_CHECK(scan.size() == 10U);

    // A compressed block is still protected by CRC over the stored bytes.
    reader.reset();
    {
        std::fstream file(compressed_path,
                          std::ios::in | std::ios::out | std::ios::binary);
        MINIKV_CHECK(file.good());
        file.seekg(24);
        char byte = 0;
        file.read(&byte, 1);
        MINIKV_CHECK(file.gcount() == 1);
        byte ^= 0x40;
        file.seekp(24);
        file.write(&byte, 1);
        file.flush();
    }
    std::shared_ptr<minikv::SSTableReader> corrupted_reader;
    const auto corrupted = minikv::SSTableReader::Open(
        compressed_path.string(), 1U, &corrupted_reader);
    MINIKV_CHECK(!corrupted.ok());
    MINIKV_CHECK(corrupted.code() == minikv::StatusCode::kCorruption);

    minikv::SSTableOptions invalid = compressed_options;
    invalid.zstd_level = 1000000;
    MINIKV_CHECK(!minikv::ValidateSSTableOptions(invalid).ok());

    std::filesystem::remove_all(dir);
    return EXIT_SUCCESS;
}
