// Differential testing of DB against std::map.
//
// Hand-written scenario tests can only pin bugs someone already thought of.
// This test instead drives the DB with a seeded random operation stream and
// checks every read against a std::map reference model, so a bug surfaces
// whenever the engine disagrees with the model, whether or not anyone
// anticipated it.
//
// Every Get is compared to the model. Scan and ScanReverse are compared to the
// model's sub-range and to each other (they must be exact mirrors). Flush and
// Close/Reopen are part of the operation mix so the reference model is checked
// across MemTable, immutable MemTable and SSTable-resident states, and across
// recovery. Snapshots are acquired at random points and their view is checked
// against a frozen copy of the model.
//
// The seed defaults to a fixed value so a failure is reproducible; override
// with MINIKV_DIFF_SEED, and scale the operation count with MINIKV_DIFF_OPS.

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include "minikv/db.h"
#include "test_support.h"

namespace {

using minikv::ScanEntry;

struct Model {
    std::map<std::string, std::string> live;

    std::vector<ScanEntry> Range(std::string_view begin, std::string_view end) const {
        std::vector<ScanEntry> rows;
        for (auto it = live.lower_bound(std::string(begin)); it != live.end(); ++it) {
            if (!end.empty() && it->first >= end) break;
            rows.push_back(ScanEntry{it->first, it->second, 0U});
        }
        return rows;
    }
};

// Prints the operation that was in flight when a check failed, plus the seed,
// so the failure can be replayed exactly.
[[noreturn]] void Fail(std::uint64_t seed, std::size_t step, const std::string& what) {
    std::cerr << "DIFF FAIL seed=" << seed << " step=" << step << ": " << what << '\n';
    std::exit(EXIT_FAILURE);
}

bool SameRows(const std::vector<ScanEntry>& a, const std::vector<ScanEntry>& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0U; i < a.size(); ++i) {
        if (a[i].key != b[i].key || a[i].value != b[i].value) return false;
    }
    return true;
}

std::string Describe(const std::vector<ScanEntry>& rows) {
    std::string out = "[";
    for (std::size_t i = 0U; i < rows.size(); ++i) {
        if (i != 0U) out += ", ";
        out += rows[i].key + "=" + rows[i].value;
    }
    return out + "]";
}

}  // namespace

int main() {
    const std::uint64_t seed = std::getenv("MINIKV_DIFF_SEED") != nullptr
                                   ? std::stoull(std::getenv("MINIKV_DIFF_SEED"))
                                   : 20261215ULL;
    const std::size_t total_ops = std::getenv("MINIKV_DIFF_OPS") != nullptr
                                      ? std::stoul(std::getenv("MINIKV_DIFF_OPS"))
                                      : 20000U;

    std::cerr << "differential: seed=" << seed << " ops=" << total_ops << '\n';
    std::mt19937_64 rng(seed);

    const auto dir = MakeTempDir("db_differential");
    std::unique_ptr<minikv::DB> db;
    // Snapshot bookkeeping: (snapshot handle, frozen model at acquire time).
    // A snapshot is bound to the DB instance that produced it; closing the DB
    // invalidates every handle, so reopen() drops them.
    std::vector<std::pair<std::shared_ptr<const minikv::Snapshot>, Model>> snapshots;
    const auto reopen = [&](std::size_t step) {
        if (db) {
            if (!db->Close().ok()) Fail(seed, step, "Close failed");
            db.reset();
        }
        snapshots.clear();
        const auto status = minikv::DB::Open({}, dir.string(), &db);
        if (!status.ok()) Fail(seed, step, "Open failed: " + status.ToString());
    };
    reopen(0U);

    Model model;

    // Key space is deliberately small so collisions, overwrites and deletes of
    // the same key happen constantly instead of exercising only the happy path.
    const auto pick_key = [&]() {
        return "k" + std::to_string(rng() % 400U);
    };
    const auto pick_value = [&]() {
        return "v" + std::to_string(rng() % 1000000U);
    };
    // Pick a boundary; 1 in 8 picks the empty (unbounded) boundary.
    const auto pick_bound = [&]() {
        if (rng() % 8U == 0U) return std::string();
        return "k" + std::to_string(rng() % 400U);
    };

    std::size_t checks = 0U;
    std::size_t reopens = 0U;
    std::size_t flushes = 0U;

    for (std::size_t step = 1U; step <= total_ops; ++step) {
        const std::uint64_t roll = rng() % 100U;

        if (roll < 40U) {
            // Put
            const auto key = pick_key();
            const auto value = pick_value();
            const auto status = db->Put(key, value);
            if (!status.ok()) Fail(seed, step, "Put failed: " + status.ToString());
            model.live[key] = value;
        } else if (roll < 55U) {
            // Delete (including deletes of keys that do not exist)
            const auto key = pick_key();
            const auto status = db->Delete(key);
            if (!status.ok()) Fail(seed, step, "Delete failed: " + status.ToString());
            model.live.erase(key);
        } else if (roll < 70U) {
            // Get, compared to the model
            const auto key = pick_key();
            std::string value;
            const auto status = db->Get(key, &value);
            const auto it = model.live.find(key);
            if (it == model.live.end()) {
                if (status.ok()) {
                    Fail(seed, step, "Get(" + key + ") returned " + value + " but model says absent");
                }
                if (status.code() != minikv::StatusCode::kNotFound) {
                    Fail(seed, step, "Get(" + key + ") absent but status is " + status.ToString());
                }
            } else {
                if (!status.ok()) {
                    Fail(seed, step, "Get(" + key + ") failed with " + status.ToString() +
                                       " but model has " + it->second);
                }
                if (value != it->second) {
                    Fail(seed, step, "Get(" + key + ") = " + value + " but model has " + it->second);
                }
            }
            ++checks;
        } else if (roll < 80U) {
            // Scan + ScanReverse over a random range, both compared to the model
            // and to each other.
            const auto begin = pick_bound();
            const auto end = pick_bound();
            if (!end.empty() && begin >= end) continue;

            const auto expected = model.Range(begin, end);
            const auto forward = db->Scan(begin, end);
            const auto reverse = db->ScanReverse(begin, end);

            if (!SameRows(forward, expected)) {
                Fail(seed, step, "Scan(" + begin + "," + end + ") = " + Describe(forward) +
                                   " but model = " + Describe(expected));
            }
            std::vector<ScanEntry> reversed_reverse(reverse.rbegin(), reverse.rend());
            if (!SameRows(reversed_reverse, expected)) {
                Fail(seed, step, "ScanReverse(" + begin + "," + end + ") = " + Describe(reverse) +
                                   " but model (reversed) = " + Describe(expected));
            }
            checks += 2U;
        } else if (roll < 85U) {
            // Flush: move the MemTable to an SSTable. The model is unchanged.
            const auto status = db->Flush();
            if (!status.ok()) Fail(seed, step, "Flush failed: " + status.ToString());
            ++flushes;
        } else if (roll < 88U) {
            // Close + reopen: every row must survive recovery.
            reopen(step);
            ++reopens;
            const auto all = db->Scan("", "");
            const auto expected = model.Range("", "");
            if (!SameRows(all, expected)) {
                Fail(seed, step, "after reopen Scan('') = " + Describe(all) +
                                   " but model = " + Describe(expected));
            }
            ++checks;
        } else if (roll < 90U) {
            // Acquire a snapshot and freeze the model alongside it.
            const auto snapshot = db->GetSnapshot();
            if (snapshot == nullptr) Fail(seed, step, "GetSnapshot returned null");
            snapshots.emplace_back(snapshot, model);
        } else if (roll < 93U && !snapshots.empty()) {
            // Verify a random live snapshot against its frozen model, then
            // release it so compaction can reclaim versions underneath it.
            const auto idx = rng() % snapshots.size();
            const auto& [snapshot, frozen] = snapshots[idx];
            std::vector<ScanEntry> rows;
            const auto status = db->Scan("", "", &rows, *snapshot);
            if (!status.ok()) Fail(seed, step, "snapshot Scan failed: " + status.ToString());
            const auto expected = frozen.Range("", "");
            if (!SameRows(rows, expected)) {
                Fail(seed, step, "snapshot Scan = " + Describe(rows) +
                                   " but frozen model = " + Describe(expected));
            }
            // Also exercise reverse under the same snapshot: must mirror.
            std::vector<ScanEntry> rrows;
            const auto rstatus = db->ScanReverse("", "", &rrows, *snapshot);
            if (!rstatus.ok()) Fail(seed, step, "snapshot ScanReverse failed: " + rstatus.ToString());
            std::vector<ScanEntry> mirrored(rrows.rbegin(), rrows.rend());
            if (!SameRows(mirrored, rows)) {
                Fail(seed, step, "snapshot ScanReverse is not the mirror of snapshot Scan");
            }
            snapshots.erase(snapshots.begin() + static_cast<std::ptrdiff_t>(idx));
            checks += 2U;
        } else if (roll < 96U) {
            // Compact: exercise merge + MVCC retention with live snapshots.
            const auto status = db->Compact();
            if (!status.ok()) Fail(seed, step, "Compact failed: " + status.ToString());
        } else {
            // Bounded Scan with limit: forward keeps the first N, reverse keeps
            // the last N, and together they must agree with the model.
            const auto begin = pick_bound();
            const auto end = pick_bound();
            if (!end.empty() && begin >= end) continue;
            const auto limit = static_cast<std::size_t>(rng() % 5U + 1U);
            const auto expected = model.Range(begin, end);
            const auto forward = db->Scan(begin, end, limit);
            const auto reverse = db->ScanReverse(begin, end, limit);

            const std::size_t forward_n = std::min(limit, expected.size());
            if (forward.size() != forward_n) {
                Fail(seed, step, "Scan limit=" + std::to_string(limit) + " returned " +
                                   std::to_string(forward.size()) + " rows, expected " +
                                   std::to_string(forward_n));
            }
            for (std::size_t i = 0U; i < forward_n; ++i) {
                if (forward[i].key != expected[i].key || forward[i].value != expected[i].value) {
                    Fail(seed, step, "Scan limit: row " + std::to_string(i) + " mismatch");
                }
            }
            const std::size_t reverse_n = forward_n;
            if (reverse.size() != reverse_n) {
                Fail(seed, step, "ScanReverse limit=" + std::to_string(limit) + " returned " +
                                   std::to_string(reverse.size()) + " rows, expected " +
                                   std::to_string(reverse_n));
            }
            // Reverse limit takes from the HIGH end: the tail of the model range.
            for (std::size_t i = 0U; i < reverse_n; ++i) {
                const auto& want = expected[expected.size() - 1U - i];
                if (reverse[i].key != want.key || reverse[i].value != want.value) {
                    Fail(seed, step, "ScanReverse limit: row " + std::to_string(i) + " mismatch");
                }
            }
            checks += 2U;
        }
    }

    // Final full verification on the latest view, then after one more reopen.
    {
        const auto all = db->Scan("", "");
        const auto expected = model.Range("", "");
        if (!SameRows(all, expected)) {
            Fail(seed, total_ops, "final Scan = " + Describe(all) + " but model = " + Describe(expected));
        }
        reopen(total_ops);
        const auto after = db->Scan("", "");
        if (!SameRows(after, expected)) {
            Fail(seed, total_ops, "post-reopen Scan = " + Describe(after) + " but model = " + Describe(expected));
        }
    }

    std::cerr << "differential: OK checks=" << checks << " flushes=" << flushes
              << " reopens=" << reopens << " live_keys=" << model.live.size()
              << " sstables=" << db->sstable_count() << '\n';

    if (!db->Close().ok()) Fail(seed, total_ops, "final Close failed");
    db.reset();
    std::filesystem::remove_all(dir);
    return EXIT_SUCCESS;
}
