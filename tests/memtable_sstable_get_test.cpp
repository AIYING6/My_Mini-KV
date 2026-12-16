#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>

#include "minikv/db.h"
#include "test_support.h"

int main() {
    const auto dir = MakeTempDir("memtable_sstable_get");
    std::unique_ptr<minikv::DB> db;
    MINIKV_CHECK(minikv::DB::Open({}, dir.string(), &db).ok());
    MINIKV_CHECK(db->Put("key", "old").ok());
    MINIKV_CHECK(db->Put("deleted", "present").ok());
    MINIKV_CHECK(db->Flush().ok());

    // Newer MemTable value must win over older SSTable value.
    MINIKV_CHECK(db->Put("key", "new").ok());
    MINIKV_CHECK(db->Delete("deleted").ok());
    std::string value;
    MINIKV_CHECK(db->Get("key", &value).ok());
    MINIKV_CHECK(value == "new");
    MINIKV_CHECK(!db->Get("deleted", &value).ok());

    MINIKV_CHECK(db->Close().ok());
    db.reset();
    std::filesystem::remove_all(dir);
    return EXIT_SUCCESS;
}
