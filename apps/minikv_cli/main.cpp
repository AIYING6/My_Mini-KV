#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "minikv/db.h"

namespace {

void PrintUsage(const char* program) {
    std::cerr
        << "Usage:\n"
        << "  " << program << " <db-dir> put <key> <value>\n"
        << "  " << program << " <db-dir> get <key>\n"
        << "  " << program << " <db-dir> del <key>\n"
        << "  " << program << " <db-dir> scan [begin] [end] [limit]\n"
        << "  " << program << " <db-dir> flush\n"
        << "  " << program << " <db-dir> compact\n"
        << "  " << program << " <db-dir> stats\n";
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        PrintUsage(argv[0]);
        return EXIT_FAILURE;
    }

    minikv::DBOptions options;
    std::unique_ptr<minikv::DB> db;
    const minikv::Status open_status = minikv::DB::Open(options, argv[1], &db);
    if (!open_status.ok()) {
        std::cerr << open_status.ToString() << '\n';
        return EXIT_FAILURE;
    }

    const std::string command = argv[2];
    minikv::Status status;
    if (command == "put" && argc == 5) {
        status = db->Put(argv[3], argv[4]);
    } else if (command == "get" && argc == 4) {
        std::string value;
        status = db->Get(argv[3], &value);
        if (status.ok()) {
            std::cout << value << '\n';
        }
    } else if (command == "del" && argc == 4) {
        status = db->Delete(argv[3]);
    } else if (command == "scan") {
        const std::string begin = argc >= 4 ? argv[3] : "";
        const std::string end = argc >= 5 ? argv[4] : "";
        std::size_t limit = 0U;
        if (argc >= 6) {
            try {
                limit = static_cast<std::size_t>(std::stoull(argv[5]));
            } catch (...) {
                std::cerr << "limit must be a non-negative integer\n";
                return EXIT_FAILURE;
            }
        }
        std::vector<minikv::ScanEntry> entries;
        status = db->Scan(begin, end, &entries, limit);
        if (status.ok()) {
            for (const auto& entry : entries) {
                std::cout << entry.key << '\t' << entry.value << '\t'
                          << entry.sequence << '\n';
            }
        }
    } else if (command == "flush" && argc == 3) {
        status = db->Flush();
    } else if (command == "compact" && argc == 3) {
        status = db->Compact();
    } else if (command == "stats" && argc == 3) {
        std::cout << "last_sequence=" << db->last_sequence() << '\n'
                  << "memtable_entries=" << db->memtable_entries() << '\n'
                  << "immutable_memtable_entries="
                  << db->immutable_memtable_entries() << '\n'
                  << "sstable_count=" << db->sstable_count() << '\n'
                  << "l0_files=" << db->level_file_count(0U) << '\n'
                  << "l1_files=" << db->level_file_count(1U) << '\n'
                  << "process_compaction_count=" << db->compaction_count() << '\n'
                  << "approx_memory_bytes="
                  << db->approximate_memory_usage() << '\n';
        status = minikv::Status::Ok();
    } else {
        PrintUsage(argv[0]);
        return EXIT_FAILURE;
    }

    if (!status.ok()) {
        std::cerr << status.ToString() << '\n';
        return status.code() == minikv::StatusCode::kNotFound ? 2 : EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
