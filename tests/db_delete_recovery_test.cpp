#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>

#include "minikv/db.h"
#include "test_support.h"

int main() {
    const auto dir = MakeTempDir("db_delete");
    {
        std::unique_ptr<minikv::DB> db;
        MINIKV_CHECK(minikv::DB::Open({}, dir.string(), &db).ok());
        MINIKV_CHECK(db->Put("gone", "old").ok());
        MINIKV_CHECK(db->Delete("gone").ok());
    }

    {
        std::unique_ptr<minikv::DB> db;
        MINIKV_CHECK(minikv::DB::Open({}, dir.string(), &db).ok());
        std::string value;
        const auto status = db->Get("gone", &value);
        MINIKV_CHECK(status.code() == minikv::StatusCode::kNotFound);
        MINIKV_CHECK(db->last_sequence() == 2U);
    }

    std::filesystem::remove_all(dir);
    return EXIT_SUCCESS;
}
