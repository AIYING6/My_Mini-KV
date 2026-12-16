#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "minikv/db.h"
#include "minikv/sstable.h"
#include "test_support.h"

namespace {

std::filesystem::path OnlySSTable(const std::filesystem::path& dir) {
    std::filesystem::path found;
    for (const auto& item : std::filesystem::directory_iterator(dir)) {
        if (item.path().extension() == ".sst") {
            if (!found.empty()) {
                return {};
            }
            found = item.path();
        }
    }
    return found;
}

std::size_t CountInternalVersions(const std::filesystem::path& path) {
    std::shared_ptr<minikv::SSTableReader> reader;
    if (!minikv::SSTableReader::Open(path.string(), 999U, &reader).ok()) {
        return 0U;
    }
    std::vector<std::pair<std::string, minikv::MemEntry>> entries;
    if (!reader->Scan("", "", &entries).ok()) {
        return 0U;
    }
    return entries.size();
}

}  // namespace

int main() {
    const auto dir = MakeTempDir("db_snapshot_compaction");
    minikv::DBOptions options;
    options.l0_compaction_trigger = 100U;
    std::unique_ptr<minikv::DB> db;
    MINIKV_CHECK(minikv::DB::Open(options, dir.string(), &db).ok());

    MINIKV_CHECK(db->Put("x", "x1").ok());  // seq1
    MINIKV_CHECK(db->Put("y", "y1").ok());  // seq2
    MINIKV_CHECK(db->Flush().ok());
    auto snapshot = db->GetSnapshot();
    MINIKV_CHECK(snapshot != nullptr && snapshot->sequence() == 2U);

    MINIKV_CHECK(db->Put("x", "x2").ok());  // seq3
    MINIKV_CHECK(db->Delete("y").ok());       // seq4
    MINIKV_CHECK(db->Put("z", "z2").ok());  // seq5
    MINIKV_CHECK(db->Flush().ok());
    MINIKV_CHECK(db->Put("x", "x3").ok());  // seq6
    MINIKV_CHECK(db->Flush().ok());

    MINIKV_CHECK(db->Compact().ok());
    MINIKV_CHECK(db->level_file_count(1U) == 1U);

    std::string value;
    MINIKV_CHECK(db->Get("x", &value, *snapshot).ok() && value == "x1");
    MINIKV_CHECK(db->Get("y", &value, *snapshot).ok() && value == "y1");
    MINIKV_CHECK(db->Get("z", &value, *snapshot).code() ==
                 minikv::StatusCode::kNotFound);
    MINIKV_CHECK(db->Get("x", &value).ok() && value == "x3");
    MINIKV_CHECK(db->Get("y", &value).code() == minikv::StatusCode::kNotFound);

    auto sst = OnlySSTable(dir);
    MINIKV_CHECK(!sst.empty());
    MINIKV_CHECK(CountInternalVersions(sst) == 6U);

    // Snapshot 生命周期结束后，手工 full compaction 可以继续 GC 历史版本。
    snapshot.reset();
    MINIKV_CHECK(db->active_snapshot_count() == 0U);
    MINIKV_CHECK(db->Compact().ok());
    sst = OnlySSTable(dir);
    MINIKV_CHECK(!sst.empty());
    MINIKV_CHECK(CountInternalVersions(sst) == 2U);  // x3 + z2；y tombstone 被回收。
    MINIKV_CHECK(db->Get("x", &value).ok() && value == "x3");
    MINIKV_CHECK(db->Get("z", &value).ok() && value == "z2");

    MINIKV_CHECK(db->Close().ok());
    db.reset();
    std::filesystem::remove_all(dir);
    return EXIT_SUCCESS;
}
