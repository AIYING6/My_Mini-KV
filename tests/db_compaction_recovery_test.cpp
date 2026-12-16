#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>

#include "minikv/db.h"
#include "test_support.h"

int main() {
    const auto dir = MakeTempDir("db_compaction_recovery");
    minikv::DBOptions options;
    options.l0_compaction_trigger = 100U;

    {
        std::unique_ptr<minikv::DB> db;
        MINIKV_CHECK(minikv::DB::Open(options, dir.string(), &db).ok());
        MINIKV_CHECK(db->Put("x", "x1").ok());
        MINIKV_CHECK(db->Put("y", "y1").ok());
        MINIKV_CHECK(db->Flush().ok());
        MINIKV_CHECK(db->Put("x", "x2").ok());
        MINIKV_CHECK(db->Delete("y").ok());
        MINIKV_CHECK(db->Put("z", "z2").ok());
        MINIKV_CHECK(db->Flush().ok());
        MINIKV_CHECK(db->Compact().ok());
        MINIKV_CHECK(db->level_file_count(1U) == 1U);
        MINIKV_CHECK(db->Close().ok());
    }

    {
        std::unique_ptr<minikv::DB> db;
        MINIKV_CHECK(minikv::DB::Open(options, dir.string(), &db).ok());
        MINIKV_CHECK(db->level_file_count(0U) == 0U);
        MINIKV_CHECK(db->level_file_count(1U) == 1U);
        std::string value;
        MINIKV_CHECK(db->Get("x", &value).ok() && value == "x2");
        MINIKV_CHECK(db->Get("y", &value).code() == minikv::StatusCode::kNotFound);
        MINIKV_CHECK(db->Get("z", &value).ok() && value == "z2");
    }

    std::filesystem::remove_all(dir);
    return EXIT_SUCCESS;
}
