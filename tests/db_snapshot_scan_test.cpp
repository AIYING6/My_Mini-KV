#include <cstdlib>
#include <filesystem>
#include <memory>
#include <vector>

#include "minikv/db.h"
#include "test_support.h"

int main() {
    const auto dir = MakeTempDir("db_snapshot_scan");
    minikv::DBOptions options;
    options.l0_compaction_trigger = 100U;
    std::unique_ptr<minikv::DB> db;
    MINIKV_CHECK(minikv::DB::Open(options, dir.string(), &db).ok());

    MINIKV_CHECK(db->Put("a", "a1").ok());
    MINIKV_CHECK(db->Put("b", "b1").ok());
    MINIKV_CHECK(db->Flush().ok());
    auto snapshot = db->GetSnapshot();
    MINIKV_CHECK(snapshot != nullptr && snapshot->sequence() == 2U);

    MINIKV_CHECK(db->Put("a", "a2").ok());
    MINIKV_CHECK(db->Delete("b").ok());
    MINIKV_CHECK(db->Put("c", "c2").ok());
    MINIKV_CHECK(db->Flush().ok());

    std::vector<minikv::ScanEntry> old_view;
    MINIKV_CHECK(db->Scan("", "", &old_view, *snapshot).ok());
    MINIKV_CHECK(old_view.size() == 2U);
    MINIKV_CHECK(old_view[0].key == "a" && old_view[0].value == "a1" &&
                 old_view[0].sequence == 1U);
    MINIKV_CHECK(old_view[1].key == "b" && old_view[1].value == "b1" &&
                 old_view[1].sequence == 2U);

    const auto current = db->Scan("", "");
    MINIKV_CHECK(current.size() == 2U);
    MINIKV_CHECK(current[0].key == "a" && current[0].value == "a2");
    MINIKV_CHECK(current[1].key == "c" && current[1].value == "c2");

    snapshot.reset();
    MINIKV_CHECK(db->Close().ok());
    db.reset();
    std::filesystem::remove_all(dir);
    return EXIT_SUCCESS;
}
