#include <cstdlib>
#include <filesystem>
#include <vector>

#include "minikv/wal.h"
#include "test_support.h"

int main() {
    const auto dir = MakeTempDir("wal_roundtrip");
    const auto path = dir / "WAL-000001.log";

    minikv::WalWriter writer;
    MINIKV_CHECK(writer.Open(path.string()).ok());

    minikv::WriteBatch first;
    MINIKV_CHECK(first.Put("a", "1").ok());
    MINIKV_CHECK(first.Put("b", "2").ok());
    MINIKV_CHECK(writer.Append(1U, first, minikv::SyncMode::kAlways).ok());

    minikv::WriteBatch second;
    MINIKV_CHECK(second.Delete("a").ok());
    MINIKV_CHECK(writer.Append(3U, second, minikv::SyncMode::kAlways).ok());
    MINIKV_CHECK(writer.Close().ok());

    std::vector<minikv::WalRecord> records;
    std::uint64_t max_sequence = 0U;
    MINIKV_CHECK(minikv::ReplayWal(
                     path.string(),
                     [&](const minikv::WalRecord& record) {
                         records.push_back(record);
                         return minikv::Status::Ok();
                     },
                     &max_sequence)
                     .ok());
    MINIKV_CHECK(records.size() == 2U);
    MINIKV_CHECK(records[0].first_sequence == 1U);
    MINIKV_CHECK(records[0].batch.size() == 2U);
    MINIKV_CHECK(records[1].first_sequence == 3U);
    MINIKV_CHECK(records[1].batch.operations()[0].type ==
                 minikv::ValueType::kDelete);
    MINIKV_CHECK(max_sequence == 3U);

    std::filesystem::remove_all(dir);
    return EXIT_SUCCESS;
}
