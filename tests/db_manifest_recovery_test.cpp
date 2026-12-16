#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>

#include "minikv/db.h"
#include "test_support.h"

int main() {
    const auto directory = MakeTempDir("db_manifest");
    {
        std::unique_ptr<minikv::DB> db;
        MINIKV_CHECK(minikv::DB::Open({}, directory.string(), &db).ok());
        MINIKV_CHECK(db->Put("alpha", "1").ok());
        MINIKV_CHECK(db->Put("beta", "2").ok());
        MINIKV_CHECK(db->Flush().ok());
        MINIKV_CHECK(db->sstable_count() == 1);
    }

    MINIKV_CHECK(std::filesystem::exists(directory / "CURRENT"));
    MINIKV_CHECK(std::filesystem::exists(directory / "MANIFEST-000001"));
    {
        std::ofstream out(directory / "999999.sst", std::ios::binary);
        out << "broken";
    }
    {
        std::unique_ptr<minikv::DB> db;
        MINIKV_CHECK(minikv::DB::Open({}, directory.string(), &db).ok());
        std::string value;
        MINIKV_CHECK(db->Get("alpha", &value).ok() && value == "1");
        MINIKV_CHECK(db->sstable_count() == 1);
    }
    return EXIT_SUCCESS;
}
