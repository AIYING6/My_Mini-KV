#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "minikv/db.h"
#include "test_support.h"

// Verifies the WAL size pre-check in the group-commit leader: a single
// oversized WriteBatch must fail on its own with InvalidArgument, and the
// writers that were queued alongside it must still commit successfully.
//
// Before the pre-check moved into the leader's group-building loop, an
// oversized batch was only rejected after the whole group had been merged,
// so wal_.Append() failed for everyone in that group.
int main() {
    const auto dir = MakeTempDir("db_oversized_isolation");
    minikv::DBOptions options;
    options.memtable_flush_bytes = 64U * 1024U * 1024U;
    options.group_commit_max_writers = 64U;
    options.group_commit_max_bytes = 256U * 1024U * 1024U;
    // A generous delay makes it very likely that all writers land in the
    // same group as the oversized one.
    options.group_commit_delay_us = 20'000U;
    options.sync_mode = minikv::SyncMode::kAlways;

    std::unique_ptr<minikv::DB> db;
    MINIKV_CHECK(minikv::DB::Open(options, dir.string(), &db).ok());

    constexpr int kNormalWriters = 12;
    std::atomic<int> ready{0};
    std::atomic<bool> start{false};
    std::atomic<int> normal_failures{0};
    std::atomic<int> oversized_ok{0};
    std::atomic<int> oversized_invalid{0};
    std::atomic<int> oversized_other{0};

    std::vector<std::thread> threads;
    threads.reserve(kNormalWriters + 1);

    // The oversized writer: a single value just over the 64 MiB WAL payload
    // limit. Built inside the thread so the allocation is not shared.
    threads.emplace_back([&] {
        ready.fetch_add(1, std::memory_order_release);
        while (!start.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }
        minikv::WriteBatch batch;
        const std::string huge(64U * 1024U * 1024U + 1U, 'h');
        if (!batch.Put("huge", huge).ok()) {
            oversized_other.fetch_add(1);
            return;
        }
        const minikv::Status status = db->Write(batch);
        if (status.ok()) {
            oversized_ok.fetch_add(1);
        } else if (status.code() == minikv::StatusCode::kInvalidArgument) {
            oversized_invalid.fetch_add(1);
        } else {
            oversized_other.fetch_add(1);
        }
    });

    for (int i = 0; i < kNormalWriters; ++i) {
        threads.emplace_back([&, i] {
            ready.fetch_add(1, std::memory_order_release);
            while (!start.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            if (!db->Put("k" + std::to_string(i), "v" + std::to_string(i)).ok()) {
                normal_failures.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }

    while (ready.load(std::memory_order_acquire) != kNormalWriters + 1) {
        std::this_thread::yield();
    }
    start.store(true, std::memory_order_release);
    for (auto& thread : threads) {
        thread.join();
    }

    // The oversized writer is rejected with the precise error code...
    MINIKV_CHECK(oversized_ok.load() == 0);
    MINIKV_CHECK(oversized_invalid.load() == 1);
    MINIKV_CHECK(oversized_other.load() == 0);

    // ...and every co-queued writer succeeded.
    MINIKV_CHECK(normal_failures.load() == 0);
    for (int i = 0; i < kNormalWriters; ++i) {
        std::string value;
        MINIKV_CHECK(db->Get("k" + std::to_string(i), &value).ok());
        MINIKV_CHECK(value == "v" + std::to_string(i));
    }
    std::string value;
    MINIKV_CHECK(db->Get("huge", &value).code() == minikv::StatusCode::kNotFound);

    // Sequence numbers advanced only for the committed writers.
    MINIKV_CHECK(db->last_sequence() == static_cast<std::uint64_t>(kNormalWriters));

    // A second oversized write after the first was rejected behaves the
    // same way: the leader is not left in a bad state.
    {
        minikv::WriteBatch batch;
        const std::string huge(64U * 1024U * 1024U + 1U, 'H');
        MINIKV_CHECK(batch.Put("huge2", huge).ok());
        const minikv::Status status = db->Write(batch);
        MINIKV_CHECK(status.code() == minikv::StatusCode::kInvalidArgument);
    }
    MINIKV_CHECK(db->Put("after", "ok").ok());
    MINIKV_CHECK(db->Get("after", &value).ok() && value == "ok");

    MINIKV_CHECK(db->Close().ok());
    db.reset();

    // Reopen: all committed data survived, the rejected writes did not.
    MINIKV_CHECK(minikv::DB::Open(options, dir.string(), &db).ok());
    for (int i = 0; i < kNormalWriters; ++i) {
        MINIKV_CHECK(db->Get("k" + std::to_string(i), &value).ok());
        MINIKV_CHECK(value == "v" + std::to_string(i));
    }
    MINIKV_CHECK(db->Get("huge", &value).code() == minikv::StatusCode::kNotFound);
    MINIKV_CHECK(db->Get("huge2", &value).code() == minikv::StatusCode::kNotFound);
    MINIKV_CHECK(db->Get("after", &value).ok() && value == "ok");
    MINIKV_CHECK(db->Close().ok());
    db.reset();

    std::filesystem::remove_all(dir);
    return EXIT_SUCCESS;
}
