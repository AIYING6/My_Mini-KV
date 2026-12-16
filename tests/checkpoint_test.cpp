#include <filesystem>

#include "minikv/segmented_wal.h"
#include "test_support.h"

int main() {
    namespace fs = std::filesystem;
    const auto directory = fs::temp_directory_path() / "minikv_checkpoint_test";
    fs::remove_all(directory);
    fs::create_directories(directory);

    const minikv::CheckpointState expected{42, 9, 7};
    MINIKV_CHECK(minikv::SaveCheckpointAtomic(directory.string(), expected).ok());

    minikv::CheckpointState actual;
    MINIKV_CHECK(minikv::LoadCheckpoint(directory.string(), &actual).ok());
    MINIKV_CHECK(actual.persisted_sequence == 42U);
    MINIKV_CHECK(actual.next_file_number == 9U);
    MINIKV_CHECK(actual.next_wal_number == 7U);

    fs::remove_all(directory);
    return 0;
}
