// Verifies DB::ScanReverse: the DB-level descending range scan.
//
// Contract under test:
//   1. ScanReverse(begin, end) emits exactly the reverse of Scan(begin, end)
//      on the same view — same keys, same values, same sequences.
//   2. `limit` counts from the HIGH end (the pagination primitive Scan lacks).
//   3. Tombstones are suppressed; snapshots freeze the view as of their sequence.
//   4. Data is merged across the active MemTable, immutable MemTable and
//      SSTables on disk, with the newest version winning regardless of layer.
//   5. Empty/unbounded ranges and invalid arguments behave as documented.

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "minikv/db.h"
#include "test_support.h"

namespace {

using minikv::ScanEntry;

// Returns the keys of a scan result in order.
std::vector<std::string> KeysOf(const std::vector<ScanEntry>& rows) {
    std::vector<std::string> keys;
    keys.reserve(rows.size());
    for (const auto& row : rows) {
        keys.push_back(row.key);
    }
    return keys;
}

// Asserts that `reverse` is the element-wise reverse of `forward`, including
// values and sequences.
int CheckMirror(const std::vector<ScanEntry>& forward,
                const std::vector<ScanEntry>& reverse) {
    MINIKV_CHECK(forward.size() == reverse.size());
    for (std::size_t i = 0U; i < forward.size(); ++i) {
        const ScanEntry& f = forward[i];
        const ScanEntry& r = reverse[forward.size() - 1U - i];
        MINIKV_CHECK(f.key == r.key);
        MINIKV_CHECK(f.value == r.value);
        MINIKV_CHECK(f.sequence == r.sequence);
    }
    return EXIT_SUCCESS;
}

}  // namespace

int main() {
    // ---- 1. MemTable-only: ScanReverse is the exact mirror of Scan ----
    {
        const auto dir = MakeTempDir("db_scan_reverse_mem");
        std::unique_ptr<minikv::DB> db;
        MINIKV_CHECK(minikv::DB::Open({}, dir.string(), &db).ok());
        for (int i = 0; i < 20; ++i) {
            MINIKV_CHECK(db->Put("key" + std::to_string(100 + i), "v" + std::to_string(i)).ok());
        }

        const auto forward = db->Scan("", "");
        const auto reverse = db->ScanReverse("", "");
        MINIKV_CHECK(forward.size() == 20U);
        MINIKV_CHECK(CheckMirror(forward, reverse) == EXIT_SUCCESS);
        MINIKV_CHECK(reverse.front().key == "key119" && reverse.front().value == "v19");
        MINIKV_CHECK(reverse.back().key == "key100" && reverse.back().value == "v0");

        // Bounded range [key103, key108): 5 keys, descending.
        const auto bounded = db->ScanReverse("key103", "key108");
        MINIKV_CHECK(KeysOf(bounded) ==
                     (std::vector<std::string>{"key107", "key106", "key105", "key104", "key103"}));

        // Upper bound only.
        const auto below = db->ScanReverse("", "key103");
        MINIKV_CHECK(KeysOf(below) == (std::vector<std::string>{"key102", "key101", "key100"}));

        // Lower bound only.
        const auto above = db->ScanReverse("key117", "");
        MINIKV_CHECK(KeysOf(above) == (std::vector<std::string>{"key119", "key118", "key117"}));

        // `end` is exclusive: a key equal to `end` must not be emitted even
        // though SeekForPrev lands on it.
        const auto exclusive = db->ScanReverse("", "key101");
        MINIKV_CHECK(KeysOf(exclusive) == (std::vector<std::string>{"key100"}));

        // Empty range between two keys.
        MINIKV_CHECK(db->ScanReverse("key100a", "key100b").empty());

        MINIKV_CHECK(db->Close().ok());
        db.reset();
        std::filesystem::remove_all(dir);
    }

    // ---- 2. limit counts from the HIGH end ----
    {
        const auto dir = MakeTempDir("db_scan_reverse_limit");
        std::unique_ptr<minikv::DB> db;
        MINIKV_CHECK(minikv::DB::Open({}, dir.string(), &db).ok());
        for (int i = 0; i < 10; ++i) {
            MINIKV_CHECK(db->Put("k" + std::to_string(i), "v").ok());
        }

        // Scan takes the smallest N; ScanReverse takes the largest N.
        const auto smallest = db->Scan("", "", 3U);
        const auto largest = db->ScanReverse("", "", 3U);
        MINIKV_CHECK(KeysOf(smallest) == (std::vector<std::string>{"k0", "k1", "k2"}));
        MINIKV_CHECK(KeysOf(largest) == (std::vector<std::string>{"k9", "k8", "k7"}));

        // limit=0 means unlimited, as in Scan. (The explicit cast avoids the
        // null-pointer-constant ambiguity between the `result*` and `limit`
        // overloads that a bare 0U would trigger.)
        MINIKV_CHECK(db->ScanReverse("", "", std::size_t{0U}).size() == 10U);

        // limit larger than the range returns everything.
        MINIKV_CHECK(db->ScanReverse("", "", 100U).size() == 10U);

        // limit interacts correctly with a bounded range and with tombstones:
        // the limit counts EMITTED rows, so suppressed keys do not consume it.
        MINIKV_CHECK(db->Delete("k8").ok());
        const auto top3_live = db->ScanReverse("", "", 3U);
        MINIKV_CHECK(KeysOf(top3_live) == (std::vector<std::string>{"k9", "k7", "k6"}));

        MINIKV_CHECK(db->Close().ok());
        db.reset();
        std::filesystem::remove_all(dir);
    }

    // ---- 3. Tombstones and overwrites across MemTable + SSTable layers ----
    {
        const auto dir = MakeTempDir("db_scan_reverse_layers");
        std::unique_ptr<minikv::DB> db;
        MINIKV_CHECK(minikv::DB::Open({}, dir.string(), &db).ok());

        // Layer 1 (becomes an SSTable).
        for (const char* key : {"a", "b", "c", "d", "e"}) {
            MINIKV_CHECK(db->Put(key, std::string("disk-") + key).ok());
        }
        MINIKV_CHECK(db->Flush().ok());
        MINIKV_CHECK(db->sstable_count() == 1U);

        // Layer 2 (active MemTable): overwrite c, delete b, add g.
        MINIKV_CHECK(db->Put("c", "mem-c").ok());
        MINIKV_CHECK(db->Delete("b").ok());
        MINIKV_CHECK(db->Put("g", "mem-g").ok());

        const auto reverse = db->ScanReverse("", "");
        MINIKV_CHECK(KeysOf(reverse) == (std::vector<std::string>{"g", "e", "d", "c", "a"}));
        // Newest version wins regardless of which layer holds it.
        MINIKV_CHECK(reverse[3].value == "mem-c");
        MINIKV_CHECK(reverse[3].sequence > reverse[4].sequence);

        // Mirror check against forward scan on the same view.
        MINIKV_CHECK(CheckMirror(db->Scan("", ""), reverse) == EXIT_SUCCESS);

        // A range that is entirely tombstoned is empty in both directions.
        MINIKV_CHECK(db->ScanReverse("b", "c").empty());
        MINIKV_CHECK(db->Scan("b", "c").empty());

        MINIKV_CHECK(db->Close().ok());
        db.reset();
        std::filesystem::remove_all(dir);
    }

    // ---- 4. Snapshot isolation: the reverse view freezes at acquire time ----
    {
        const auto dir = MakeTempDir("db_scan_reverse_snapshot");
        std::unique_ptr<minikv::DB> db;
        MINIKV_CHECK(minikv::DB::Open({}, dir.string(), &db).ok());
        for (const char* key : {"a", "b", "c", "d"}) {
            MINIKV_CHECK(db->Put(key, std::string("v1-") + key).ok());
        }
        MINIKV_CHECK(db->Flush().ok());

        const auto snapshot = db->GetSnapshot();
        MINIKV_CHECK(snapshot != nullptr);

        // Mutate after the snapshot: overwrite, delete, insert.
        MINIKV_CHECK(db->Put("a", "v2-a").ok());
        MINIKV_CHECK(db->Delete("c").ok());
        MINIKV_CHECK(db->Put("e", "v2-e").ok());
        // Force the mutations into a second SSTable so the snapshot read has to
        // consult multiple on-disk layers with sequence filtering.
        MINIKV_CHECK(db->Flush().ok());
        MINIKV_CHECK(db->sstable_count() == 2U);

        // Latest view.
        const auto latest = db->ScanReverse("", "");
        MINIKV_CHECK(KeysOf(latest) == (std::vector<std::string>{"e", "d", "b", "a"}));
        MINIKV_CHECK(latest.back().value == "v2-a");

        // Snapshot view: unchanged, as of the moment it was taken.
        std::vector<ScanEntry> snapshot_rows;
        MINIKV_CHECK(db->ScanReverse("", "", &snapshot_rows, *snapshot).ok());
        MINIKV_CHECK(KeysOf(snapshot_rows) == (std::vector<std::string>{"d", "c", "b", "a"}));
        MINIKV_CHECK(snapshot_rows.back().value == "v1-a");

        // The snapshot's reverse view mirrors its forward view.
        std::vector<ScanEntry> snapshot_forward;
        MINIKV_CHECK(db->Scan("", "", &snapshot_forward, *snapshot).ok());
        MINIKV_CHECK(CheckMirror(snapshot_forward, snapshot_rows) == EXIT_SUCCESS);

        // Snapshot + limit still counts from the high end of the frozen view.
        std::vector<ScanEntry> snapshot_top2;
        MINIKV_CHECK(db->ScanReverse("", "", &snapshot_top2, *snapshot, 2U).ok());
        MINIKV_CHECK(KeysOf(snapshot_top2) == (std::vector<std::string>{"d", "c"}));

        // Snapshot + bounded range.
        std::vector<ScanEntry> snapshot_range;
        MINIKV_CHECK(db->ScanReverse("b", "d", &snapshot_range, *snapshot).ok());
        MINIKV_CHECK(KeysOf(snapshot_range) == (std::vector<std::string>{"c", "b"}));

        // Foreign snapshot is rejected.
        const auto other_dir = MakeTempDir("db_scan_reverse_foreign");
        std::unique_ptr<minikv::DB> other;
        MINIKV_CHECK(minikv::DB::Open({}, other_dir.string(), &other).ok());
        const auto foreign = other->GetSnapshot();
        std::vector<ScanEntry> rejected;
        MINIKV_CHECK(!db->ScanReverse("", "", &rejected, *foreign).ok());
        MINIKV_CHECK(rejected.empty());
        MINIKV_CHECK(other->Close().ok());
        other.reset();
        std::filesystem::remove_all(other_dir);

        MINIKV_CHECK(db->Close().ok());
        db.reset();
        std::filesystem::remove_all(dir);
    }

    // ---- 5. SSTable-only path: reverse after everything is on disk ----
    {
        const auto dir = MakeTempDir("db_scan_reverse_sstable");
        std::unique_ptr<minikv::DB> db;
        MINIKV_CHECK(minikv::DB::Open({}, dir.string(), &db).ok());
        for (int i = 0; i < 50; ++i) {
            const auto n = std::to_string(1000 + i);
            MINIKV_CHECK(db->Put("user" + n, "profile-" + n).ok());
        }
        MINIKV_CHECK(db->Flush().ok());
        MINIKV_CHECK(db->memtable_entries() == 0U);

        const auto forward = db->Scan("", "");
        const auto reverse = db->ScanReverse("", "");
        MINIKV_CHECK(forward.size() == 50U);
        MINIKV_CHECK(CheckMirror(forward, reverse) == EXIT_SUCCESS);
        MINIKV_CHECK(reverse.front().key == "user1049");
        MINIKV_CHECK(reverse.back().key == "user1000");

        // Reverse pagination walks the whole keyspace in pages of 10 without
        // overlap or gaps — the canonical use case for ScanReverse.
        std::vector<std::string> walked;
        std::string cursor = "";  // exclusive upper bound for the next page
        for (int page = 0; page < 5; ++page) {
            const auto rows = db->ScanReverse("", cursor, 10U);
            MINIKV_CHECK(rows.size() == 10U);
            for (const auto& row : rows) {
                walked.push_back(row.key);
            }
            cursor = rows.back().key;
        }
        MINIKV_CHECK(walked.size() == 50U);
        MINIKV_CHECK(walked == KeysOf(reverse));

        MINIKV_CHECK(db->Close().ok());
        db.reset();
        std::filesystem::remove_all(dir);
    }

    // ---- 6. Persistence: reverse scan is identical after reopen ----
    {
        auto dir = MakeTempDir("db_scan_reverse_reopen");
        std::vector<ScanEntry> before;
        {
            std::unique_ptr<minikv::DB> db;
            MINIKV_CHECK(minikv::DB::Open({}, dir.string(), &db).ok());
            for (const char* key : {"alpha", "bravo", "charlie", "delta"}) {
                MINIKV_CHECK(db->Put(key, std::string("v-") + key).ok());
            }
            MINIKV_CHECK(db->Delete("bravo").ok());
            before = db->ScanReverse("", "");
            MINIKV_CHECK(db->Close().ok());
        }
        {
            std::unique_ptr<minikv::DB> db;
            MINIKV_CHECK(minikv::DB::Open({}, dir.string(), &db).ok());
            const auto after = db->ScanReverse("", "");
            MINIKV_CHECK(after.size() == before.size());
            for (std::size_t i = 0U; i < after.size(); ++i) {
                MINIKV_CHECK(after[i].key == before[i].key);
                MINIKV_CHECK(after[i].value == before[i].value);
            }
            MINIKV_CHECK(KeysOf(after) == (std::vector<std::string>{"delta", "charlie", "alpha"}));
            MINIKV_CHECK(db->Close().ok());
        }
        std::filesystem::remove_all(dir);
    }

    // ---- 7. Argument validation and degenerate inputs ----
    {
        const auto dir = MakeTempDir("db_scan_reverse_args");
        std::unique_ptr<minikv::DB> db;
        MINIKV_CHECK(minikv::DB::Open({}, dir.string(), &db).ok());

        // Empty DB.
        MINIKV_CHECK(db->ScanReverse("", "").empty());
        MINIKV_CHECK(db->ScanReverse("a", "z").empty());

        // begin >= end is rejected, matching Scan.
        std::vector<ScanEntry> rows;
        MINIKV_CHECK(!db->ScanReverse("z", "a", &rows).ok());
        MINIKV_CHECK(!db->ScanReverse("same", "same", &rows).ok());

        // Null output pointer is rejected.
        MINIKV_CHECK(!db->ScanReverse("", "", static_cast<std::vector<ScanEntry>*>(nullptr)).ok());

        // A failed call must not leave stale data in the output vector.
        MINIKV_CHECK(db->Put("x", "y").ok());
        std::vector<ScanEntry> stale;
        MINIKV_CHECK(db->ScanReverse("", "", &stale).ok());
        MINIKV_CHECK(stale.size() == 1U);
        MINIKV_CHECK(!db->ScanReverse("z", "a", &stale).ok());
        MINIKV_CHECK(stale.empty());

        // Single key at the very top of the keyspace.
        const auto top = db->ScanReverse("", "");
        MINIKV_CHECK(top.size() == 1U && top[0].key == "x" && top[0].value == "y");

        MINIKV_CHECK(db->Close().ok());
        db.reset();
        std::filesystem::remove_all(dir);
    }

    return EXIT_SUCCESS;
}
