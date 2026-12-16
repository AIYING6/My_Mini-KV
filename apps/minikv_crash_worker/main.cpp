#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <unistd.h>

#include "minikv/db.h"

namespace {

std::string KeyFor(std::uint64_t index) {
    std::ostringstream out;
    out << "ack_" << std::setw(8) << std::setfill('0') << index;
    return out.str();
}

std::string ValueFor(std::uint64_t index) {
    return "value_" + std::to_string(index);
}

bool PersistProgress(const std::string& path, std::uint64_t value) {
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) {
        std::cerr << "open progress failed: " << std::strerror(errno) << '\n';
        return false;
    }
    const std::string text = std::to_string(value) + "\n";
    std::size_t done = 0U;
    while (done < text.size()) {
        const ssize_t n = ::write(fd, text.data() + done, text.size() - done);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            std::cerr << "write progress failed\n";
            ::close(fd);
            return false;
        }
        done += static_cast<std::size_t>(n);
    }
    const bool ok = ::fdatasync(fd) == 0;
    if (!ok) {
        std::cerr << "fdatasync progress failed: " << std::strerror(errno) << '\n';
    }
    ::close(fd);
    return ok;
}

std::uint64_t LoadProgress(const std::string& path) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return 0U;
    }
    char buf[64]{};
    const ssize_t n = ::read(fd, buf, sizeof(buf) - 1U);
    ::close(fd);
    if (n <= 0) {
        return 0U;
    }
    try {
        return std::stoull(std::string(buf, static_cast<std::size_t>(n)));
    } catch (...) {
        return 0U;
    }
}

minikv::DBOptions CampaignOptions() {
    minikv::DBOptions options;
    // Keep automatic rotation out of deterministic crash scenarios. The worker
    // explicitly calls Flush()/Compact() when it wants to enter those windows.
    options.memtable_flush_bytes = 64U * 1024U * 1024U;
    options.wal_segment_bytes = 8U * 1024U;
    options.group_commit_delay_us = 0U;
    options.l0_compaction_trigger = 1000U;
    return options;
}

bool AckPut(minikv::DB* db, const std::string& progress_path,
            std::uint64_t index) {
    const auto status = db->Put(KeyFor(index), ValueFor(index));
    if (!status.ok()) {
        std::cerr << status.ToString() << '\n';
        return false;
    }
    // The oracle advances only after DB::Put() has acknowledged success.
    return PersistProgress(progress_path, index);
}

int WriteLoop(const std::string& db_dir, const std::string& progress_path,
              std::uint64_t sleep_us) {
    auto options = CampaignOptions();
    options.memtable_flush_bytes = 8U * 1024U;

    std::unique_ptr<minikv::DB> db;
    const auto open = minikv::DB::Open(options, db_dir, &db);
    if (!open.ok()) {
        std::cerr << open.ToString() << '\n';
        return 2;
    }

    std::uint64_t i = LoadProgress(progress_path) + 1U;
    for (;;) {
        if (!AckPut(db.get(), progress_path, i)) {
            return 3;
        }
        if ((i % 32U) == 0U) {
            std::cout << "acked=" << i << '\n' << std::flush;
        }
        ++i;
        if (sleep_us > 0U) {
            std::this_thread::sleep_for(std::chrono::microseconds(sleep_us));
        }
    }
}

int DeterministicCrash(const std::string& point, const std::string& db_dir,
                       const std::string& progress_path) {
    const bool write_point = point == "after_wal_sync";
    const bool flush_point = point == "after_sstable_build" ||
                             point == "before_manifest_save" ||
                             point == "after_manifest_save" ||
                             point == "before_wal_reclaim";
    const bool compaction_point = point == "before_compaction_manifest";
    if (!write_point && !flush_point && !compaction_point) {
        std::cerr << "unknown deterministic crash point: " << point << '\n';
        return 7;
    }

    std::unique_ptr<minikv::DB> db;
    const auto open = minikv::DB::Open(CampaignOptions(), db_dir, &db);
    if (!open.ok()) {
        std::cerr << open.ToString() << '\n';
        return 2;
    }

    std::uint64_t next = LoadProgress(progress_path) + 1U;
    if (compaction_point) {
        // Build three durable L0 tables while the crash injector is disabled.
        for (int table = 0; table < 3; ++table) {
            for (int j = 0; j < 24; ++j, ++next) {
                if (!AckPut(db.get(), progress_path, next)) {
                    return 3;
                }
            }
            const auto flush = db->Flush();
            if (!flush.ok()) {
                std::cerr << flush.ToString() << '\n';
                return 8;
            }
        }
    } else {
        // Establish an acknowledged durable prefix before entering the crash
        // window. These are exactly the records verify-mode must recover.
        for (int j = 0; j < 48; ++j, ++next) {
            if (!AckPut(db.get(), progress_path, next)) {
                return 3;
            }
        }
    }

    if (::setenv("MINIKV_CRASH_POINT", point.c_str(), 1) != 0) {
        std::cerr << "setenv failed: " << std::strerror(errno) << '\n';
        return 9;
    }
    std::cout << "ARMED_CRASH_POINT point=" << point
              << " frontier=" << LoadProgress(progress_path) << '\n'
              << std::flush;

    if (write_point) {
        // This Put is WAL-synced, then killed before success can be returned and
        // before the external acknowledged frontier advances.
        const auto status = db->Put(KeyFor(next), ValueFor(next));
        std::cerr << "UNEXPECTED_SURVIVAL " << status.ToString() << '\n';
    } else if (flush_point) {
        const auto status = db->Flush();
        std::cerr << "UNEXPECTED_SURVIVAL " << status.ToString() << '\n';
    } else {
        const auto status = db->Compact();
        std::cerr << "UNEXPECTED_SURVIVAL " << status.ToString() << '\n';
    }
    return 10;
}

int Verify(const std::string& db_dir, const std::string& progress_path) {
    const std::uint64_t frontier = LoadProgress(progress_path);
    std::unique_ptr<minikv::DB> db;
    const auto open = minikv::DB::Open(CampaignOptions(), db_dir, &db);
    if (!open.ok()) {
        std::cerr << "VERIFY_OPEN_FAILED " << open.ToString() << '\n';
        return 5;
    }
    for (std::uint64_t i = 1U; i <= frontier; ++i) {
        std::string value;
        const auto status = db->Get(KeyFor(i), &value);
        if (!status.ok() || value != ValueFor(i)) {
            std::cerr << "VERIFY_MISSING index=" << i << " status="
                      << status.ToString() << " value=" << value << '\n';
            return 6;
        }
    }
    std::cout << "CRASH_RECOVERY_VERIFY_OK frontier=" << frontier << '\n';
    return 0;
}

void Usage(const char* argv0) {
    std::cerr << "Usage:\n"
              << "  " << argv0 << " write <db-dir> <progress-file> [sleep-us]\n"
              << "  " << argv0 << " crash <point> <db-dir> <progress-file>\n"
              << "  " << argv0 << " verify <db-dir> <progress-file>\n";
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        Usage(argv[0]);
        return EXIT_FAILURE;
    }
    const std::string mode = argv[1];
    if (mode == "write") {
        std::uint64_t sleep_us = 1000U;
        if (argc >= 5) {
            try {
                sleep_us = std::stoull(argv[4]);
            } catch (...) {
                Usage(argv[0]);
                return EXIT_FAILURE;
            }
        }
        return WriteLoop(argv[2], argv[3], sleep_us);
    }
    if (mode == "crash" && argc >= 5) {
        return DeterministicCrash(argv[2], argv[3], argv[4]);
    }
    if (mode == "verify") {
        return Verify(argv[2], argv[3]);
    }
    Usage(argv[0]);
    return EXIT_FAILURE;
}
