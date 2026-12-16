#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "minikv/db.h"
#include "test_support.h"

int main() {
    const auto dir = MakeTempDir("db_scan");
    std::unique_ptr<minikv::DB> db;
    MINIKV_CHECK(minikv::DB::Open({}, dir.string(), &db).ok());
    MINIKV_CHECK(db->Put("d", "4").ok());
    MINIKV_CHECK(db->Put("a", "1").ok());
    MINIKV_CHECK(db->Put("c", "3").ok());
    MINIKV_CHECK(db->Put("b", "2").ok());
    MINIKV_CHECK(db->Delete("c").ok());

    const auto entries = db->Scan("a", "d");
    MINIKV_CHECK(entries.size() == 2U);
    MINIKV_CHECK(entries[0].key == "a");
    MINIKV_CHECK(entries[1].key == "b");

    const auto limited = db->Scan("", "", 2U);
    MINIKV_CHECK(limited.size() == 2U);
    MINIKV_CHECK(limited[0].key == "a");
    MINIKV_CHECK(limited[1].key == "b");

    MINIKV_CHECK(db->Close().ok());
    db.reset();
    std::filesystem::remove_all(dir);

    // ---- Regression: bounds must be enforced on SSTable-resident data ----
    // MemTable children arrive pre-clipped to [begin, end), which historically
    // masked a bug where SSTable children ignored the range entirely once the
    // MemTable was empty. Every row below must respect BOTH bounds.
    {
        const auto sstable_dir = MakeTempDir("db_scan_sstable_bounds");
        std::unique_ptr<minikv::DB> sstable_db;
        MINIKV_CHECK(minikv::DB::Open({}, sstable_dir.string(), &sstable_db).ok());
        for (const char* key : {"a", "b", "c", "d", "e"}) {
            MINIKV_CHECK(sstable_db->Put(key, std::string("v-") + key).ok());
        }
        MINIKV_CHECK(sstable_db->Flush().ok());
        MINIKV_CHECK(sstable_db->memtable_entries() == 0U);

        struct Bound {
            const char* begin;
            const char* end;
            std::vector<std::string> expected;
        };
        const std::vector<Bound> bounds = {
            {"b", "c", {"b"}},
            {"a", "c", {"a", "b"}},
            {"b", "d", {"b", "c"}},
            {"", "c", {"a", "b"}},
            {"c", "", {"c", "d", "e"}},
            {"", "", {"a", "b", "c", "d", "e"}},
            {"b", "b", {}},  // empty range
            {"x", "z", {}},  // above every key
        };
        for (const Bound& bound : bounds) {
            const auto rows = sstable_db->Scan(bound.begin, bound.end);
            MINIKV_CHECK(rows.size() == bound.expected.size());
            for (std::size_t i = 0U; i < bound.expected.size(); ++i) {
                MINIKV_CHECK(rows[i].key == bound.expected[i]);
            }
        }

        // limit applies within the bounded range on disk, not to the file.
        const auto page = sstable_db->Scan("a", "e", 2U);
        MINIKV_CHECK(page.size() == 2U);
        MINIKV_CHECK(page[0].key == "a" && page[1].key == "b");

        MINIKV_CHECK(sstable_db->Close().ok());
        sstable_db.reset();
        std::filesystem::remove_all(sstable_dir);
    }
    return EXIT_SUCCESS;
}
