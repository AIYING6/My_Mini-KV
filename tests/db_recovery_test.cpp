#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>

#include "minikv/db.h"
#include "test_support.h"

int main() {
    const auto dir = MakeTempDir("db_recovery");
    {
        std::unique_ptr<minikv::DB> db;
        MINIKV_CHECK(minikv::DB::Open({}, dir.string(), &db).ok());
        MINIKV_CHECK(db->Put("name", "alice").ok());
        MINIKV_CHECK(db->Put("city", "shanghai").ok());
        MINIKV_CHECK(db->last_sequence() == 2U);
    }

    {
        std::unique_ptr<minikv::DB> db;
        MINIKV_CHECK(minikv::DB::Open({}, dir.string(), &db).ok());
        std::string value;
        MINIKV_CHECK(db->Get("name", &value).ok());
        MINIKV_CHECK(value == "alice");
        MINIKV_CHECK(db->Get("city", &value).ok());
        MINIKV_CHECK(value == "shanghai");
        MINIKV_CHECK(db->last_sequence() == 2U);
    }

    std::filesystem::remove_all(dir);
    return EXIT_SUCCESS;
}
