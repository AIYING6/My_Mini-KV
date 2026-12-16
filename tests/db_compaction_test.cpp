#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "minikv/db.h"
#include "test_support.h"

int main() {
    const auto dir = MakeTempDir("db_compaction");
    minikv::DBOptions options;
    options.l0_compaction_trigger = 100U;

    std::unique_ptr<minikv::DB> db;
    MINIKV_CHECK(minikv::DB::Open(options, dir.string(), &db).ok());

    MINIKV_CHECK(db->Put("a", "a1").ok());
    MINIKV_CHECK(db->Put("b", "b1").ok());
    MINIKV_CHECK(db->Put("gone", "old").ok());
    MINIKV_CHECK(db->Flush().ok());

    MINIKV_CHECK(db->Put("a", "a2").ok());
    MINIKV_CHECK(db->Put("c", "c2").ok());
    MINIKV_CHECK(db->Delete("gone").ok());
    MINIKV_CHECK(db->Flush().ok());

    MINIKV_CHECK(db->Put("d", "d3").ok());
    MINIKV_CHECK(db->Flush().ok());
    MINIKV_CHECK(db->level_file_count(0U) == 3U);
    MINIKV_CHECK(db->sstable_count() == 3U);

    MINIKV_CHECK(db->Compact().ok());
    MINIKV_CHECK(db->compaction_count() == 1U);
    MINIKV_CHECK(db->level_file_count(0U) == 0U);
    MINIKV_CHECK(db->level_file_count(1U) == 1U);
    MINIKV_CHECK(db->sstable_count() == 1U);

    std::string value;
    MINIKV_CHECK(db->Get("a", &value).ok() && value == "a2");
    MINIKV_CHECK(db->Get("b", &value).ok() && value == "b1");
    MINIKV_CHECK(db->Get("c", &value).ok() && value == "c2");
    MINIKV_CHECK(db->Get("d", &value).ok() && value == "d3");
    MINIKV_CHECK(db->Get("gone", &value).code() == minikv::StatusCode::kNotFound);

    const auto scan = db->Scan("", "");
    MINIKV_CHECK(scan.size() == 4U);
    MINIKV_CHECK(scan[0].key == "a" && scan[0].value == "a2");
    MINIKV_CHECK(scan[3].key == "d" && scan[3].value == "d3");

    std::size_t sst_files = 0U;
    for (const auto& item : std::filesystem::directory_iterator(dir)) {
        if (item.path().extension() == ".sst") {
            ++sst_files;
        }
    }
    MINIKV_CHECK(sst_files == 1U);
    MINIKV_CHECK(db->Close().ok());
    db.reset();
    std::filesystem::remove_all(dir);
    return EXIT_SUCCESS;
}
