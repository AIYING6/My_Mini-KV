#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <vector>

#include "minikv/sstable.h"
#include "test_support.h"

int main() {
    const auto dir = MakeTempDir("sstable_corruption");
    const auto path = dir / "000001.sst";
    const std::vector<std::pair<std::string, minikv::MemEntry>> entries{
        {"alpha", {1U, false, "one"}}, {"beta", {2U, false, "two"}}};
    minikv::SSTableMeta meta;
    MINIKV_CHECK(minikv::BuildSSTableAtomic(path.string(), 1U, entries, {}, &meta).ok());

    // Flip a byte in the first data block, after the 20-byte header.
    {
        std::fstream file(path, std::ios::in | std::ios::out | std::ios::binary);
        MINIKV_CHECK(file.good());
        file.seekg(25);
        char byte = 0;
        file.read(&byte, 1);
        MINIKV_CHECK(file.gcount() == 1);
        byte ^= 0x20;
        file.seekp(25);
        file.write(&byte, 1);
        file.flush();
    }

    std::shared_ptr<minikv::SSTableReader> reader;
    const minikv::Status open_status =
        minikv::SSTableReader::Open(path.string(), 1U, &reader);
    // Open decodes the first block to recover smallest_key, so corruption is
    // detected immediately.
    MINIKV_CHECK(!open_status.ok());
    MINIKV_CHECK(open_status.code() == minikv::StatusCode::kCorruption);

    std::filesystem::remove_all(dir);
    return EXIT_SUCCESS;
}
