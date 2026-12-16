#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>

#include "minikv/db.h"
#include "test_support.h"

int main() {
    const auto dir = MakeTempDir("db_compression_recovery");
    minikv::DBOptions options;
    options.sstable_compression = minikv::CompressionType::kZstd;
    options.sstable_zstd_level = 3;
    options.l0_compaction_trigger = 100U;

    const std::string compressible_value(4096U, 'x');
    {
        std::unique_ptr<minikv::DB> db;
        MINIKV_CHECK(minikv::DB::Open(options, dir.string(), &db).ok());
        for (int i = 0; i < 32; ++i) {
            MINIKV_CHECK(db->Put("key-" + std::to_string(i),
                                 compressible_value + std::to_string(i))
                             .ok());
        }
        MINIKV_CHECK(db->Flush().ok());
        MINIKV_CHECK(db->Put("key-3", "new-value").ok());
        MINIKV_CHECK(db->Delete("key-4").ok());
        MINIKV_CHECK(db->Flush().ok());
        MINIKV_CHECK(db->Compact().ok());
        MINIKV_CHECK(db->Close().ok());
        // Sequential Close() is explicitly idempotent.
        MINIKV_CHECK(db->Close().ok());
    }

    // Compression is self-describing in SSTable v3 index entries. Reopening
    // with a different output policy must still read existing compressed files.
    minikv::DBOptions reopen_options = options;
    reopen_options.sstable_compression = minikv::CompressionType::kNone;
    {
        std::unique_ptr<minikv::DB> db;
        MINIKV_CHECK(minikv::DB::Open(reopen_options, dir.string(), &db).ok());
        std::string value;
        MINIKV_CHECK(db->Get("key-3", &value).ok() && value == "new-value");
        MINIKV_CHECK(db->Get("key-4", &value).code() == minikv::StatusCode::kNotFound);
        MINIKV_CHECK(db->Get("key-7", &value).ok());
        MINIKV_CHECK(value == compressible_value + "7");
        MINIKV_CHECK(db->Close().ok());
    }

    std::filesystem::remove_all(dir);
    return EXIT_SUCCESS;
}
