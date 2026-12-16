#include <cstddef>
#include <cstdint>
#include <fstream>
#include <memory>
#include <string>
#include <unistd.h>
#include <vector>

#include "minikv/sstable.h"

namespace {

const std::string& fuzzPath() {
    static const std::string path =
        "/tmp/minikv-sstable-fuzz-" +
        std::to_string(static_cast<long long>(::getpid())) + ".sst";
    return path;
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    if (size > (1U << 20U)) return 0;

    // Exercise the standalone data-block decoder regardless of whether the
    // input happens to form a complete SSTable file.
    std::vector<std::pair<std::string, minikv::MemEntry>> entries;
    std::vector<std::uint32_t> restart_offsets;
    (void)minikv::DecodeDataBlock(
        std::string_view(reinterpret_cast<const char*>(data), size),
        &entries, &restart_offsets);

    const std::string& path = fuzzPath();
    {
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        if (!output) return 0;
        output.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
    }

    std::shared_ptr<minikv::SSTableReader> reader;
    const auto status = minikv::SSTableReader::Open(path, 1U, &reader);
    if (status.ok() && reader) {
        minikv::Status get_status;
        (void)reader->Get("fuzz-key", &get_status);
        entries.clear();
        (void)reader->Scan("", "", &entries);
    }
    return 0;
}
