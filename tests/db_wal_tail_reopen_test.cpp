#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>

#include "minikv/db.h"
#include "minikv/wal.h"
#include "test_support.h"

namespace {

namespace fs = std::filesystem;

bool AppendValidRecord(const fs::path& path, std::uint64_t sequence,
                       std::string_view key) {
    minikv::WalWriter writer;
    minikv::WriteBatch batch;
    if (!writer.Open(path.string()).ok() ||
        !batch.Put(std::string(key), "value").ok() ||
        !writer.Append(sequence, batch, minikv::SyncMode::kAlways).ok()) {
        return false;
    }
    return writer.Close().ok();
}

bool CheckRecoveryAfterTruncation(std::size_t trailing_bytes) {
    const auto dir = MakeTempDir("db_wal_tail_" + std::to_string(trailing_bytes));
    const auto wal_path = dir / "WAL-000001.log";
    const auto incomplete_path = dir / "scratch.log";
    if (!AppendValidRecord(wal_path, 1U, "before_crash") ||
        !AppendValidRecord(incomplete_path, 2U, "incomplete")) {
        return false;
    }

    const auto valid_bytes = fs::file_size(wal_path);
    std::ifstream src(incomplete_path, std::ios::binary);
    std::string partial(trailing_bytes, '\0');
    src.read(partial.data(), static_cast<std::streamsize>(partial.size()));
    if (!src || src.gcount() != static_cast<std::streamsize>(partial.size())) {
        return false;
    }
    src.close();
    {
        std::ofstream dst(wal_path, std::ios::binary | std::ios::app);
        dst.write(partial.data(), static_cast<std::streamsize>(partial.size()));
        if (!dst) return false;
    }
    fs::remove(incomplete_path);

    minikv::DBOptions opts;
    opts.group_commit_delay_us = 0U;
    std::unique_ptr<minikv::DB> db;
    if (!minikv::DB::Open(opts, dir.string(), &db).ok()) return false;
    // Recovery must remove only the incomplete record, not the valid one.
    if (fs::file_size(wal_path) != valid_bytes) return false;
    std::string value;
    if (!db->Get("before_crash", &value).ok() || value != "value") return false;
    if (db->Get("incomplete", &value).ok()) return false;
    if (!db->Put("after_crash", "persisted").ok() ||
        !db->Close().ok()) return false;
    db.reset();

    if (!minikv::DB::Open(opts, dir.string(), &db).ok()) return false;
    if (!db->Get("before_crash", &value).ok() || value != "value") return false;
    if (!db->Get("after_crash", &value).ok() || value != "persisted") return false;
    if (db->Get("incomplete", &value).ok()) return false;
    if (db->last_sequence() != 2U || !db->Close().ok()) return false;
    db.reset();
    fs::remove_all(dir);
    return true;
}

bool CheckChecksumCorruptionIsNeverTruncated() {
    const auto dir = MakeTempDir("db_wal_tail_crc");
    const auto wal_path = dir / "WAL-000001.log";
    if (!AppendValidRecord(wal_path, 1U, "safe") ||
        !AppendValidRecord(wal_path, 2U, "corrupt")) return false;

    const auto size_before = fs::file_size(wal_path);
    {
        std::fstream file(wal_path, std::ios::in | std::ios::out | std::ios::binary);
        if (!file) return false;
        file.seekg(static_cast<std::streamoff>(size_before - 1U));
        char byte = '\0';
        file.read(&byte, 1);
        if (!file) return false;
        file.seekp(static_cast<std::streamoff>(size_before - 1U));
        byte ^= 1;
        file.write(&byte, 1);
        if (!file) return false;
    }

    std::unique_ptr<minikv::DB> db;
    const auto status = minikv::DB::Open({}, dir.string(), &db);
    if (status.ok() || status.code() != minikv::StatusCode::kCorruption ||
        fs::file_size(wal_path) != size_before) return false;
    fs::remove_all(dir);
    return true;
}

}  // namespace

int main() {
    // Both incomplete headers and incomplete payloads must be repaired.
    MINIKV_CHECK(CheckRecoveryAfterTruncation(10U));
    MINIKV_CHECK(CheckRecoveryAfterTruncation(27U));
    MINIKV_CHECK(CheckChecksumCorruptionIsNeverTruncated());
    return EXIT_SUCCESS;
}