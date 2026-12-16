#include <cstdlib>
#include <filesystem>
#include <fcntl.h>
#include <unistd.h>

#include "minikv/wal.h"
#include "test_support.h"

int main() {
    const auto dir = MakeTempDir("wal_tail");
    const auto path = dir / "WAL-000001.log";

    minikv::WalWriter writer;
    MINIKV_CHECK(writer.Open(path.string()).ok());
    minikv::WriteBatch batch;
    MINIKV_CHECK(batch.Put("safe", "value").ok());
    MINIKV_CHECK(writer.Append(1U, batch, minikv::SyncMode::kAlways).ok());
    MINIKV_CHECK(writer.Close().ok());

    const int fd = ::open(path.c_str(), O_WRONLY | O_APPEND | O_CLOEXEC);
    MINIKV_CHECK(fd >= 0);
    const char partial_header[7] = {'x', 'x', 'x', 'x', 'x', 'x', 'x'};
    MINIKV_CHECK(::write(fd, partial_header, sizeof(partial_header)) ==
                 static_cast<ssize_t>(sizeof(partial_header)));
    MINIKV_CHECK(::close(fd) == 0);

    std::size_t count = 0U;
    MINIKV_CHECK(minikv::ReplayWal(
                     path.string(),
                     [&](const minikv::WalRecord&) {
                         ++count;
                         return minikv::Status::Ok();
                     })
                     .ok());
    MINIKV_CHECK(count == 1U);

    std::filesystem::remove_all(dir);
    return EXIT_SUCCESS;
}
