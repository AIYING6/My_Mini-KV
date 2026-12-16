#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>

#include "minikv/db.h"
#include "test_support.h"

int main() {
    const auto dir = MakeTempDir("db_auto_flush");
    minikv::DBOptions options;
    options.memtable_flush_bytes = 256U;
    options.sstable_block_bytes = 256U;
    options.sstable_restart_interval = 2U;

    std::unique_ptr<minikv::DB> db;
    MINIKV_CHECK(minikv::DB::Open(options, dir.string(), &db).ok());
    for (int index = 0; index < 20; ++index) {
        MINIKV_CHECK(db->Put("key-" + std::to_string(index),
                             std::string(64U, static_cast<char>('a' + index % 10)))
                         .ok());
    }
    MINIKV_CHECK(db->sstable_count() > 0U);
    std::string value;
    MINIKV_CHECK(db->Get("key-0", &value).ok());
    MINIKV_CHECK(value.size() == 64U);
    MINIKV_CHECK(db->Get("key-19", &value).ok());

    MINIKV_CHECK(db->Close().ok());
    db.reset();
    std::filesystem::remove_all(dir);
    return EXIT_SUCCESS;
}
