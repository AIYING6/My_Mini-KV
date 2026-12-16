#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "minikv/segmented_wal.h"
#include "minikv/wal.h"
#include "test_support.h"

int main() {
    namespace fs = std::filesystem;
    const auto directory = fs::temp_directory_path() / "minikv_segwal_test";
    fs::remove_all(directory);
    fs::create_directories(directory);

    constexpr std::size_t kRotateBytes = 1024U;
    constexpr int kRecords = 80;

    minikv::SegmentedWal wal;
    MINIKV_CHECK(wal.Open(directory.string(), kRotateBytes).ok());
    for (int i = 0; i < kRecords; ++i) {
        minikv::WriteBatch batch;
        MINIKV_CHECK(batch.Put("k" + std::to_string(i), std::string(40, 'x')).ok());
        MINIKV_CHECK(wal.Append(static_cast<std::uint64_t>(i + 1), batch,
                                minikv::SyncMode::kNever)
                         .ok());
    }
    MINIKV_CHECK(wal.Sync().ok());

    // ---- Rotation boundary invariants ----
    // Rotation happens *after* an append that reaches the threshold, so every
    // sealed segment must be >= kRotateBytes and the active (last) segment
    // must be < kRotateBytes. This pins the in-memory byte counter to the
    // actual on-disk size at the exact decision point.
    {
        const auto segments = minikv::SegmentedWal::List(directory.string());
        MINIKV_CHECK(segments.size() >= 2U);
        for (std::size_t i = 0; i + 1U < segments.size(); ++i) {
            MINIKV_CHECK(segments[i].bytes >= kRotateBytes);
        }
        MINIKV_CHECK(segments.back().bytes < kRotateBytes);
        // Segments are numbered contiguously from 1 with no gaps.
        for (std::size_t i = 0; i < segments.size(); ++i) {
            MINIKV_CHECK(segments[i].number == static_cast<std::uint64_t>(i + 1));
        }
    }
    MINIKV_CHECK(wal.Close().ok());

    std::uint64_t max_sequence = 0;
    std::uint64_t count = 0;
    MINIKV_CHECK(minikv::SegmentedWal::Replay(
                     directory.string(), 0,
                     [&](const minikv::WalRecord&) {
                         ++count;
                         return minikv::Status::Ok();
                     },
                     &max_sequence)
                     .ok());
    MINIKV_CHECK(count == kRecords);
    MINIKV_CHECK(max_sequence == kRecords);

    // ---- Re-open: byte counter must be seeded from the existing file ----
    // Re-opening continues on the last segment, which already holds bytes.
    // If the counter started at 0 instead of the real size, the next append
    // would wrongly skip rotation; if it were too large, it would rotate
    // immediately. Either way the invariant below would break.
    {
        MINIKV_CHECK(wal.Open(directory.string(), kRotateBytes).ok());
        const auto before = minikv::SegmentedWal::List(directory.string());
        const std::uint64_t active = wal.active_segment();
        const auto active_it = std::find_if(before.begin(), before.end(),
                                            [&](const auto& s) { return s.number == active; });
        MINIKV_CHECK(active_it != before.end());

        // Append until rotation fires; it must fire no earlier than the
        // real remaining headroom, and no later than one record past it.
        std::uint64_t sequence = kRecords;
        std::size_t appended = 0;
        std::uint64_t new_active = active;
        for (; appended < 200U; ++appended) {
            ++sequence;
            minikv::WriteBatch batch;
            MINIKV_CHECK(batch.Put("r" + std::to_string(appended), std::string(40, 'y')).ok());
            MINIKV_CHECK(wal.Append(sequence, batch, minikv::SyncMode::kNever).ok());
            if (wal.active_segment() != active) {
                new_active = wal.active_segment();
                break;
            }
        }
        MINIKV_CHECK(new_active == active + 1U);
        MINIKV_CHECK(appended >= 1U);
        const auto after = minikv::SegmentedWal::List(directory.string());
        const auto sealed_it = std::find_if(after.begin(), after.end(),
                                            [&](const auto& s) { return s.number == active; });
        MINIKV_CHECK(sealed_it != after.end());
        MINIKV_CHECK(sealed_it->bytes >= kRotateBytes);
        // Rotation should not need a full segment's worth of records from a
        // segment that was already near the threshold.
        MINIKV_CHECK(appended < 20U);
        MINIKV_CHECK(wal.Close().ok());

        std::uint64_t replayed = 0;
        std::uint64_t replay_max = 0;
        MINIKV_CHECK(minikv::SegmentedWal::Replay(
                         directory.string(), 0,
                         [&](const minikv::WalRecord&) {
                             ++replayed;
                             return minikv::Status::Ok();
                         },
                         &replay_max)
                         .ok());
        MINIKV_CHECK(replayed == static_cast<std::uint64_t>(kRecords) + appended + 1U);
        MINIKV_CHECK(replay_max == sequence);
    }

    // ---- WalWriter byte counter agrees with the file on disk ----
    {
        const auto path = (directory / "counter.sst.wal").string();
        minikv::WalWriter writer;
        MINIKV_CHECK(writer.Open(path).ok());
        MINIKV_CHECK(writer.bytes_written() == 0U);
        minikv::WriteBatch batch;
        MINIKV_CHECK(batch.Put("a", "1234567890").ok());
        MINIKV_CHECK(writer.Append(1U, batch, minikv::SyncMode::kNever).ok());
        const auto first_size = fs::file_size(path);
        MINIKV_CHECK(first_size > 0U);
        MINIKV_CHECK(writer.bytes_written() == first_size);
        MINIKV_CHECK(batch.Put("b", "1234567890").ok());
        MINIKV_CHECK(writer.Append(2U, batch, minikv::SyncMode::kNever).ok());
        MINIKV_CHECK(writer.bytes_written() == fs::file_size(path));
        MINIKV_CHECK(writer.bytes_written() > first_size);
        MINIKV_CHECK(writer.Close().ok());

        // Re-open an existing file: counter must start at the real size.
        minikv::WalWriter reopened;
        MINIKV_CHECK(reopened.Open(path).ok());
        MINIKV_CHECK(reopened.bytes_written() == fs::file_size(path));
        MINIKV_CHECK(reopened.Close().ok());
    }

    fs::remove_all(directory);
    return EXIT_SUCCESS;
}
