#include <cstdlib>
#include <filesystem>
#include <memory>

#include "minikv/db.h"
#include "test_support.h"

int main() {
    const auto dir = MakeTempDir("db_scan_merge");
    std::unique_ptr<minikv::DB> db;
    MINIKV_CHECK(minikv::DB::Open({}, dir.string(), &db).ok());
    MINIKV_CHECK(db->Put("a", "old-a").ok());
    MINIKV_CHECK(db->Put("b", "old-b").ok());
    MINIKV_CHECK(db->Put("c", "old-c").ok());
    MINIKV_CHECK(db->Flush().ok());
    MINIKV_CHECK(db->Put("a", "new-a").ok());
    MINIKV_CHECK(db->Delete("b").ok());
    MINIKV_CHECK(db->Put("d", "new-d").ok());

    const auto scan = db->Scan("a", "z");
    MINIKV_CHECK(scan.size() == 3U);
    MINIKV_CHECK(scan[0].key == "a" && scan[0].value == "new-a");
    MINIKV_CHECK(scan[1].key == "c" && scan[1].value == "old-c");
    MINIKV_CHECK(scan[2].key == "d" && scan[2].value == "new-d");

    MINIKV_CHECK(db->Close().ok());
    db.reset();
    std::filesystem::remove_all(dir);
    return EXIT_SUCCESS;
}
