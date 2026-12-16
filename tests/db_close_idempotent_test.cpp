#include <cstdlib>
#include <filesystem>
#include <memory>
#include <thread>

#include "minikv/db.h"
#include "test_support.h"

int main() {
    const auto dir = MakeTempDir("db_close_idempotent");
    minikv::DBOptions options;

    std::unique_ptr<minikv::DB> db;
    MINIKV_CHECK(minikv::DB::Open(options, dir.string(), &db).ok());
    MINIKV_CHECK(db->Put("key", "value").ok());

    minikv::Status first;
    minikv::Status second;
    std::thread left([&] { first = db->Close(); });
    std::thread right([&] { second = db->Close(); });
    left.join();
    right.join();

    MINIKV_CHECK(first.ok());
    MINIKV_CHECK(second.ok());
    MINIKV_CHECK(db->Close().ok());

    std::filesystem::remove_all(dir);
    return EXIT_SUCCESS;
}
