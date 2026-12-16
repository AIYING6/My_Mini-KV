#include <cstdlib>
#include <filesystem>
#include <fstream>

#include "minikv/wal.h"
#include "test_support.h"

int main() {
    const auto dir = MakeTempDir("wal_corrupt");
    const auto path = dir / "WAL-000001.log";

    minikv::WalWriter writer;
    MINIKV_CHECK(writer.Open(path.string()).ok());
    minikv::WriteBatch batch;
    MINIKV_CHECK(batch.Put("hello", "world").ok());
    MINIKV_CHECK(writer.Append(1U, batch, minikv::SyncMode::kAlways).ok());
    MINIKV_CHECK(writer.Close().ok());

    {
        std::fstream file(path, std::ios::in | std::ios::out | std::ios::binary);
        MINIKV_CHECK(file.good());
        file.seekg(30);
        char byte = '\0';
        file.read(&byte, 1);
        MINIKV_CHECK(file.gcount() == 1);
        byte ^= 0x01;
        file.seekp(30);
        file.write(&byte, 1);
        file.flush();
    }

    const minikv::Status status = minikv::ReplayWal(
        path.string(), [](const minikv::WalRecord&) { return minikv::Status::Ok(); });
    MINIKV_CHECK(!status.ok());
    MINIKV_CHECK(status.code() == minikv::StatusCode::kCorruption);

    std::filesystem::remove_all(dir);
    return EXIT_SUCCESS;
}
