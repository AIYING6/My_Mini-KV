#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>

#include "minikv/db.h"
#include "minikv/manifest.h"
#include "test_support.h"

int main() {
    const auto dir = MakeTempDir("db_flush_recovery");
    {
        std::unique_ptr<minikv::DB> db;
        MINIKV_CHECK(minikv::DB::Open({}, dir.string(), &db).ok());
        MINIKV_CHECK(db->Put("alpha", "one").ok());
        MINIKV_CHECK(db->Put("beta", "two").ok());
        MINIKV_CHECK(db->Flush().ok());
        MINIKV_CHECK(db->sstable_count() == 1U);
        MINIKV_CHECK(db->memtable_entries() == 0U);
        MINIKV_CHECK(std::filesystem::exists(dir / "000001.sst"));

        // Background flush must not truncate a WAL still shared with foreground writers.
        // Manifest.last_sequence is the durable boundary; recovery skips older WAL records.
        MINIKV_CHECK(std::filesystem::file_size(dir / "WAL-000001.log") > 0U);
        minikv::ManifestState manifest;
        MINIKV_CHECK(minikv::Manifest::LoadOrCreate(dir.string(), &manifest).ok());
        MINIKV_CHECK(manifest.last_sequence == 2U);
        MINIKV_CHECK(db->Close().ok());
    }
    {
        std::unique_ptr<minikv::DB> db;
        MINIKV_CHECK(minikv::DB::Open({}, dir.string(), &db).ok());
        std::string value;
        MINIKV_CHECK(db->Get("alpha", &value).ok());
        MINIKV_CHECK(value == "one");
        MINIKV_CHECK(db->Get("beta", &value).ok());
        MINIKV_CHECK(value == "two");
        MINIKV_CHECK(db->last_sequence() == 2U);
        MINIKV_CHECK(db->sstable_count() == 1U);
        MINIKV_CHECK(db->Close().ok());
    }
    std::filesystem::remove_all(dir);
    return EXIT_SUCCESS;
}
