#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>

#include "minikv/sstable.h"
#include "minikv/wal.h"

namespace {

void Usage(const char* program) {
    std::cerr << "Usage:\n"
              << "  " << program << " wal <WAL-file>\n"
              << "  " << program << " sstable <file-number> <SSTable-file>\n";
}

}  // namespace

int main(int argc, char** argv) {
    if (argc >= 2 && std::string(argv[1]) == "wal" && argc == 3) {
        std::size_t record_index = 0U;
        const minikv::Status status = minikv::ReplayWal(
            argv[2],
            [&](const minikv::WalRecord& record) {
                std::cout << "record=" << record_index++
                          << " first_sequence=" << record.first_sequence
                          << " operations=" << record.batch.size() << '\n';
                std::uint64_t sequence = record.first_sequence;
                for (const auto& operation : record.batch.operations()) {
                    std::cout << "  seq=" << sequence++ << " type="
                              << (operation.type == minikv::ValueType::kPut ? "PUT"
                                                                            : "DELETE")
                              << " key=" << operation.key;
                    if (operation.type == minikv::ValueType::kPut) {
                        std::cout << " value_bytes=" << operation.value.size();
                    }
                    std::cout << '\n';
                }
                return minikv::Status::Ok();
            });
        if (!status.ok()) {
            std::cerr << status.ToString() << '\n';
            return EXIT_FAILURE;
        }
        return EXIT_SUCCESS;
    }

    if (argc == 4 && std::string(argv[1]) == "sstable") {
        std::uint64_t file_number = 0U;
        try {
            file_number = std::stoull(argv[2]);
        } catch (const std::exception&) {
            std::cerr << "file-number must be an integer\n";
            return EXIT_FAILURE;
        }
        std::shared_ptr<minikv::SSTableReader> reader;
        const minikv::Status status =
            minikv::SSTableReader::Open(argv[3], file_number, &reader);
        if (!status.ok()) {
            std::cerr << status.ToString() << '\n';
            return EXIT_FAILURE;
        }
        const auto& meta = reader->meta();
        std::cout << "file_number=" << meta.file_number << '\n'
                  << "file_size=" << meta.file_size << '\n'
                  << "entry_count=" << meta.entry_count << '\n'
                  << "data_block_count=" << meta.data_block_count << '\n'
                  << "smallest_key=" << meta.smallest_key << '\n'
                  << "largest_key=" << meta.largest_key << '\n'
                  << "smallest_sequence=" << meta.smallest_sequence << '\n'
                  << "largest_sequence=" << meta.largest_sequence << '\n';
        return EXIT_SUCCESS;
    }

    Usage(argv[0]);
    return EXIT_FAILURE;
}
