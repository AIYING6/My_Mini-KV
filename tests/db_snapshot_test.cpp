#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>

#include "minikv/db.h"
#include "test_support.h"

int main() {
    const auto dir = MakeTempDir("db_snapshot");
    minikv::DBOptions options;
    options.l0_compaction_trigger = 100U;
    std::unique_ptr<minikv::DB> db;
    MINIKV_CHECK(minikv::DB::Open(options, dir.string(), &db).ok());

    MINIKV_CHECK(db->Put("name", "alice").ok());
    MINIKV_CHECK(db->Put("city", "shanghai").ok());
    auto snapshot = db->GetSnapshot();
    MINIKV_CHECK(snapshot != nullptr && snapshot->sequence() == 2U);
    MINIKV_CHECK(db->active_snapshot_count() == 1U);

    MINIKV_CHECK(db->Put("name", "bob").ok());
    MINIKV_CHECK(db->Delete("city").ok());
    MINIKV_CHECK(db->Put("new", "later").ok());

    std::string value;
    MINIKV_CHECK(db->Get("name", &value).ok() && value == "bob");
    MINIKV_CHECK(db->Get("city", &value).code() == minikv::StatusCode::kNotFound);
    MINIKV_CHECK(db->Get("new", &value).ok() && value == "later");

    MINIKV_CHECK(db->Get("name", &value, *snapshot).ok() && value == "alice");
    MINIKV_CHECK(db->Get("city", &value, *snapshot).ok() && value == "shanghai");
    MINIKV_CHECK(db->Get("new", &value, *snapshot).code() ==
                 minikv::StatusCode::kNotFound);

    snapshot.reset();
    MINIKV_CHECK(db->active_snapshot_count() == 0U);
    MINIKV_CHECK(db->Close().ok());
    db.reset();
    std::filesystem::remove_all(dir);
    return EXIT_SUCCESS;
}
