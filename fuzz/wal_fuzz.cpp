#include <cstddef>
#include <cstdint>
#include <fstream>
#include <string>
#include <string_view>
#include <unistd.h>

#include "minikv/wal.h"

namespace {

const std::string& fuzzPath() {
    static const std::string path =
        "/tmp/minikv-wal-fuzz-" + std::to_string(static_cast<long long>(::getpid())) +
        ".log";
    return path;
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    if (size > (1U << 20U)) return 0;

    const std::string& path = fuzzPath();
    {
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        if (!output) return 0;
        output.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
    }

    std::uint64_t max_sequence = 0U;
    (void)minikv::ReplayWal(
        path,
        [](const minikv::WalRecord&) { return minikv::Status::Ok(); },
        &max_sequence);
    return 0;
}
