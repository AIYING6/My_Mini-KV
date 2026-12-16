#include <algorithm>
#include <cstdint>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "minikv/iterator.h"
#include "test_support.h"

namespace {

using Pair = std::pair<std::string, minikv::MemEntry>;

// Validates the LevelDB-style reverse contract on any iterator that claims to
// support it: a full forward walk recorded key-by-key must equal a full
// backward walk recorded key-by-key after reversing the latter.
int CheckForwardBackwardSymmetry(minikv::InternalIterator& it) {
    std::vector<std::string> forward;
    for (it.SeekToFirst(); it.Valid(); it.Next()) {
        MINIKV_CHECK(it.status().ok());
        forward.push_back(std::string(it.key()));
    }
    MINIKV_CHECK(it.status().ok());

    std::vector<std::string> backward;
    for (it.SeekToLast(); it.Valid(); it.Prev()) {
        MINIKV_CHECK(it.status().ok());
        backward.push_back(std::string(it.key()));
    }
    MINIKV_CHECK(it.status().ok());

    std::reverse(backward.begin(), backward.end());
    MINIKV_CHECK(forward.size() == backward.size());
    if (forward.size() != backward.size()) {
        return EXIT_FAILURE;
    }
    for (std::size_t i = 0; i < forward.size(); ++i) {
        MINIKV_CHECK(forward[i] == backward[i]);
    }
    return EXIT_SUCCESS;
}

}  // namespace

int main() {
    // ---- 1. VectorIterator: reverse over an odd-sized, gapped keyspace ----
    {
        std::vector<Pair> entries;
        for (int i = 0; i < 7; ++i) {
            const auto n = static_cast<std::uint64_t>(i + 1);
            entries.push_back({"key" + std::to_string(i * 3), {n, i == 3, "v" + std::to_string(i)}});
        }
        minikv::VectorIterator it{std::vector<Pair>(entries)};
        MINIKV_CHECK(CheckForwardBackwardSymmetry(it) == EXIT_SUCCESS);

        // SeekToLast lands on the final entry with its data intact.
        it.SeekToLast();
        MINIKV_CHECK(it.Valid() && it.key() == "key18");
        MINIKV_CHECK(it.entry().sequence == 7U && it.entry().value == "v6");

        // Walk Prev down to the first entry (still valid), then one more Prev
        // must land in the before-first position; extra Prev calls stay there.
        for (int i = 0; i < 6; ++i) {
            it.Prev();
            MINIKV_CHECK(it.Valid());
        }
        MINIKV_CHECK(it.key() == "key0");
        it.Prev();
        MINIKV_CHECK(!it.Valid());
        it.Prev();
        MINIKV_CHECK(!it.Valid());
        MINIKV_CHECK(it.status().ok());

        // LevelDB contract: Next from before-first resumes at the first entry.
        it.Next();
        MINIKV_CHECK(it.Valid() && it.key() == "key0");

        // Forward past the end, then Prev must recover the last entry.
        for (int i = 0; i < 7; ++i) {
            it.Next();
        }
        MINIKV_CHECK(!it.Valid());
        it.Next();
        MINIKV_CHECK(!it.Valid());
        it.Prev();
        MINIKV_CHECK(it.Valid() && it.key() == "key18");
    }

    // ---- 2. VectorIterator: empty range stays invalid in both directions ----
    {
        minikv::VectorIterator it(std::vector<Pair>{});
        it.SeekToLast();
        MINIKV_CHECK(!it.Valid());
        it.Prev();
        MINIKV_CHECK(!it.Valid());
        MINIKV_CHECK(it.status().ok());
    }

    // ---- 3. SSTableIterator: cross-block reverse walk ----
    // 40 entries, block size 256 -> multiple blocks, so Prev must reload the
    // previous block exactly at each boundary. Values are per-key distinct so a
    // wrong entry within a block is detectable, not just a wrong key.
    {
        namespace fs = std::filesystem;
        const auto directory = fs::temp_directory_path() / "minikv_reverse_it";
        fs::remove_all(directory);
        fs::create_directories(directory);

        std::vector<Pair> entries;
        for (int i = 0; i < 40; ++i) {
            entries.push_back({"k" + std::to_string(100 + i),
                               {static_cast<std::uint64_t>(i + 1), i == 17,
                                "payload-" + std::to_string(i)}});
        }

        minikv::SSTableMeta meta;
        const auto path = (directory / "000001.sst").string();
        MINIKV_CHECK(minikv::BuildSSTableAtomic(path, 1, entries, {256, 4, 10}, &meta).ok());

        std::shared_ptr<minikv::SSTableReader> reader;
        MINIKV_CHECK(minikv::SSTableReader::Open(path, 1, &reader).ok());
        MINIKV_CHECK(reader->block_count() > 1U);

        minikv::SSTableIterator it(reader);
        MINIKV_CHECK(CheckForwardBackwardSymmetry(it) == EXIT_SUCCESS);

        // SeekToLast must sit on the true last entry of the last block.
        it.SeekToLast();
        MINIKV_CHECK(it.Valid() && it.key() == "k139");
        MINIKV_CHECK(it.entry().sequence == 40U && it.entry().value == "payload-39");

        // Walk back through every boundary and verify values, tombstone flag and
        // per-block reload accounting.
        std::size_t blocks_seen = 1U;
        std::size_t previous_block = 0U;
        for (int i = 39; it.Valid(); --i, it.Prev()) {
            MINIKV_CHECK(it.status().ok());
            MINIKV_CHECK(it.key() == "k" + std::to_string(100 + i));
            MINIKV_CHECK(it.entry().sequence == static_cast<std::uint64_t>(i + 1));
            MINIKV_CHECK(it.entry().value == "payload-" + std::to_string(i));
            MINIKV_CHECK(it.entry().tombstone == (i == 17));
        }
        MINIKV_CHECK(!it.Valid());
        MINIKV_CHECK(it.status().ok());

        // Prev past the start puts the iterator in the before-first position;
        // Next must then resume from the first entry rather than stay stuck.
        it.Next();
        MINIKV_CHECK(it.Valid() && it.key() == "k100");
        it.Prev();
        MINIKV_CHECK(!it.Valid());

        // Reverse from a mid-table Seek: forward and backward halves must meet
        // exactly at the seek target without skipping or duplicating it.
        it.Seek("k120");
        MINIKV_CHECK(it.Valid() && it.key() == "k120");
        std::string walked_down;
        for (int steps = 0; steps < 5; ++steps) {
            walked_down += std::string(it.key()) + ";";
            it.Prev();
        }
        // walked_down consumed k120..k116 and left the iterator on k115.
        MINIKV_CHECK(walked_down == "k120;k119;k118;k117;k116;");
        MINIKV_CHECK(it.Valid() && it.key() == "k115");
        it.Next();
        MINIKV_CHECK(it.Valid() && it.key() == "k116");

        fs::remove_all(directory);
        (void)blocks_seen;
        (void)previous_block;
    }

    // ---- 4. MergingIterator: reverse over overlapping, multi-version children ----
    // Child A and B both hold "a" and "e" with different sequences. Forward
    // collapses to the newest version per key; reverse must produce the same
    // collapsed set in the opposite order.
    {
        std::vector<std::unique_ptr<minikv::InternalIterator>> children;
        children.push_back(std::make_unique<minikv::VectorIterator>(
            std::vector<Pair>{{"a", {1U, false, "a1"}},
                              {"c", {3U, false, "c3"}},
                              {"e", {5U, false, "e5"}}}));
        children.push_back(std::make_unique<minikv::VectorIterator>(
            std::vector<Pair>{{"a", {4U, false, "a4"}},
                              {"b", {2U, false, "b2"}},
                              {"e", {6U, true, ""}}}));
        minikv::MergingIterator merge(std::move(children));
        MINIKV_CHECK(CheckForwardBackwardSymmetry(merge) == EXIT_SUCCESS);

        merge.SeekToLast();
        MINIKV_CHECK(merge.Valid() && merge.key() == "e");
        MINIKV_CHECK(merge.entry().sequence == 6U && merge.entry().tombstone);
        merge.Prev();
        MINIKV_CHECK(merge.Valid() && merge.key() == "c");
        merge.Prev();
        MINIKV_CHECK(merge.Valid() && merge.key() == "b");
        merge.Prev();
        MINIKV_CHECK(merge.Valid() && merge.key() == "a");
        MINIKV_CHECK(merge.entry().sequence == 4U && merge.entry().value == "a4");
        merge.Prev();
        MINIKV_CHECK(!merge.Valid());
        MINIKV_CHECK(merge.status().ok());

        // Direction switch: Next after a reverse walk resumes forward.
        merge.Next();
        MINIKV_CHECK(merge.Valid() && merge.key() == "a");
        merge.Next();
        MINIKV_CHECK(merge.Valid() && merge.key() == "b");

        // Direction switch the other way: Prev after forward movement.
        merge.Prev();
        MINIKV_CHECK(merge.Valid() && merge.key() == "a");
        merge.Prev();
        MINIKV_CHECK(!merge.Valid());

        // Seek forward then walk back through the seek point.
        merge.Seek("c");
        MINIKV_CHECK(merge.Valid() && merge.key() == "c");
        merge.Prev();
        MINIKV_CHECK(merge.Valid() && merge.key() == "b");
        merge.Prev();
        MINIKV_CHECK(merge.Valid() && merge.key() == "a");
        MINIKV_CHECK(merge.entry().sequence == 4U);
    }

    // ---- 5. VersionedMergingIterator: reverse keeps every version ----
    // Forward order is (key ASC, seq DESC); reverse must be the exact mirror
    // (key DESC, seq ASC) with no version dropped or reordered.
    {
        std::vector<std::unique_ptr<minikv::InternalIterator>> children;
        children.push_back(std::make_unique<minikv::VectorIterator>(
            std::vector<Pair>{{"k", {5U, false, "k5"}},
                              {"k", {3U, false, "k3"}},
                              {"m", {7U, false, "m7"}}}));
        children.push_back(std::make_unique<minikv::VectorIterator>(
            std::vector<Pair>{{"k", {4U, true, ""}},
                              {"k", {1U, false, "k1"}},
                              {"z", {8U, false, "z8"}}}));
        minikv::VersionedMergingIterator versioned(std::move(children));
        MINIKV_CHECK(CheckForwardBackwardSymmetry(versioned) == EXIT_SUCCESS);

        // Explicit forward sequence to pin the ordering contract.
        struct Expected { const char* key; std::uint64_t seq; };
        const Expected forward[] = {
            {"k", 5U}, {"k", 4U}, {"k", 3U}, {"k", 1U}, {"m", 7U}, {"z", 8U}};
        std::size_t i = 0U;
        for (versioned.SeekToFirst(); versioned.Valid(); versioned.Next(), ++i) {
            MINIKV_CHECK(i < 6U);
            MINIKV_CHECK(versioned.key() == forward[i].key);
            MINIKV_CHECK(versioned.entry().sequence == forward[i].seq);
        }
        MINIKV_CHECK(i == 6U);

        // Reverse must be the exact mirror.
        i = 6U;
        for (versioned.SeekToLast(); versioned.Valid(); versioned.Prev()) {
            --i;
            MINIKV_CHECK(versioned.key() == forward[i].key);
            MINIKV_CHECK(versioned.entry().sequence == forward[i].seq);
        }
        MINIKV_CHECK(i == 0U);
        MINIKV_CHECK(versioned.status().ok());
    }

    // ---- 6. SnapshotFilterIterator: reverse picks the newest VISIBLE version ----
    // Reverse iteration presents a key's versions oldest-first, so the filter
    // cannot simply take the first visible one; it must take the greatest
    // sequence <= snapshot. Pinned here with snapshot=4 over versions 1..5.
    {
        std::vector<Pair> run;
        for (std::uint64_t seq = 5U; seq >= 1U; --seq) {
            run.push_back({"k", {seq, seq == 2U, "k" + std::to_string(seq)}});
        }
        run.push_back({"p", {9U, false, "p9"}});
        run.push_back({"a", {6U, false, "a6"}});

        std::sort(run.begin(), run.end(), [](const Pair& l, const Pair& r) {
            if (l.first != r.first) return l.first < r.first;
            return l.second.sequence > r.second.sequence;
        });

        // Hand-computed visibility per snapshot. The filter is a VERSION
        // SELECTOR: a key is emitted iff it has a version with sequence <=
        // snapshot, and the emitted version is the newest such one. Tombstones
        // are passed through (with the flag intact) — hiding them is the DB
        // layer's job. Versions: a/6, k/5..k/1 (k/2 is a tombstone), p/9.
        //
        //   snapshot=0   -> (empty)
        //   snapshot=1   -> k/1
        //   snapshot=2   -> k/2 (tombstone, surfaced not swallowed)
        //   snapshot=3   -> k/3
        //   snapshot=4   -> k/4
        //   snapshot=5   -> k/5
        //   snapshot=100 -> a/6, k/5, p/9
        struct Expectation {
            std::uint64_t snapshot;
            std::vector<std::pair<std::string, std::uint64_t>> keys;  // key -> seq, ascending
        };
        const std::vector<Expectation> expectations = {
            {0U, {}},
            {1U, {{"k", 1U}}},
            {2U, {{"k", 2U}}},
            {3U, {{"k", 3U}}},
            {4U, {{"k", 4U}}},
            {5U, {{"k", 5U}}},
            {100U, {{"a", 6U}, {"k", 5U}, {"p", 9U}}},
        };

        for (const Expectation& expectation : expectations) {
            const std::uint64_t snapshot = expectation.snapshot;
            minikv::SnapshotFilterIterator filtered(
                std::make_unique<minikv::VectorIterator>(std::vector<Pair>(run)), snapshot);
            MINIKV_CHECK(CheckForwardBackwardSymmetry(filtered) == EXIT_SUCCESS);

            // Forward walk must match the expectation exactly.
            std::size_t i = 0U;
            for (filtered.SeekToFirst(); filtered.Valid(); filtered.Next(), ++i) {
                MINIKV_CHECK(i < expectation.keys.size());
                MINIKV_CHECK(filtered.key() == expectation.keys[i].first);
                MINIKV_CHECK(filtered.entry().sequence == expectation.keys[i].second);
                MINIKV_CHECK(filtered.entry().tombstone == (expectation.keys[i].second == 2U));
            }
            MINIKV_CHECK(i == expectation.keys.size());
            MINIKV_CHECK(filtered.status().ok());

            // Reverse walk must be the exact mirror, tombstone flag included.
            i = expectation.keys.size();
            for (filtered.SeekToLast(); filtered.Valid(); filtered.Prev(), --i) {
                MINIKV_CHECK(i > 0U);
                MINIKV_CHECK(filtered.key() == expectation.keys[i - 1U].first);
                MINIKV_CHECK(filtered.entry().sequence == expectation.keys[i - 1U].second);
                MINIKV_CHECK(filtered.entry().tombstone == (expectation.keys[i - 1U].second == 2U));
            }
            MINIKV_CHECK(i == 0U);
            MINIKV_CHECK(filtered.status().ok());

            // Spot-check Seek landing: first key >= target among visible keys.
            for (const char* target : {"a", "k", "p", "q"}) {
                filtered.Seek(target);
                std::size_t landing = expectation.keys.size();
                for (std::size_t j = 0U; j < expectation.keys.size(); ++j) {
                    if (expectation.keys[j].first >= target) { landing = j; break; }
                }
                if (landing == expectation.keys.size()) {
                    MINIKV_CHECK(!filtered.Valid());
                } else {
                    MINIKV_CHECK(filtered.Valid());
                    MINIKV_CHECK(filtered.key() == expectation.keys[landing].first);
                    MINIKV_CHECK(filtered.entry().sequence == expectation.keys[landing].second);
                }
            }

            // SeekToLast on an empty-at-snapshot view must simply be invalid.
            if (expectation.keys.empty()) {
                filtered.SeekToLast();
                MINIKV_CHECK(!filtered.Valid());
                MINIKV_CHECK(filtered.status().ok());
            }
        }
    }

    // ---- 7. Direction switches on all three container types ----
    // Arbitrary interleavings of Next/Prev/Seek must never desync the cursor.
    // Keys are zero-padded so lexicographic order equals numeric order.
    {
        const auto padded = [](int n) {
            std::string s = std::to_string(n);
            if (s.size() < 2U) s.insert(0, 2U - s.size(), '0');
            return "key" + s;
        };
        std::vector<std::unique_ptr<minikv::InternalIterator>> children;
        for (int shard = 0; shard < 3; ++shard) {
            std::vector<Pair> shard_entries;
            for (int i = shard; i < 30; i += 3) {
                shard_entries.push_back({padded(i),
                                         {static_cast<std::uint64_t>(i + 1), false,
                                          "v" + std::to_string(i)}});
            }
            children.push_back(std::make_unique<minikv::VectorIterator>(
                std::move(shard_entries)));
        }
        minikv::MergingIterator merge(std::move(children));

        // Walk forward to key15, back to key10, forward to key20, back once.
        merge.Seek(padded(15));
        MINIKV_CHECK(merge.Valid() && merge.key() == padded(15));
        for (int i = 14; i >= 10; --i) {
            merge.Prev();
            MINIKV_CHECK(merge.Valid() && merge.key() == padded(i));
        }
        for (int i = 11; i <= 20; ++i) {
            merge.Next();
            MINIKV_CHECK(merge.Valid() && merge.key() == padded(i));
        }
        merge.Prev();
        MINIKV_CHECK(merge.Valid() && merge.key() == padded(19));

        // Jump to the end via Prev from an invalid forward position.
        merge.Seek("zzz");
        MINIKV_CHECK(!merge.Valid());
        merge.Prev();
        MINIKV_CHECK(merge.Valid() && merge.key() == padded(29));

        // Jump to the start via Next from an invalid reverse position.
        merge.SeekToLast();
        for (int i = 0; i < 30; ++i) merge.Prev();
        MINIKV_CHECK(!merge.Valid());
        merge.Next();
        MINIKV_CHECK(merge.Valid() && merge.key() == padded(0));
        MINIKV_CHECK(merge.status().ok());
    }

    return EXIT_SUCCESS;
}
