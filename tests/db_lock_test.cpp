#include <cstdlib>
#include <filesystem>
#include <memory>

#include "minikv/db.h"
#include "test_support.h"

int main() {
    const auto dir = MakeTempDir("db_lock");
    std::unique_ptr<minikv::DB> first;
    MINIKV_CHECK(minikv::DB::Open({}, dir.string(), &first).ok());

    std::unique_ptr<minikv::DB> second;
    const auto busy = minikv::DB::Open({}, dir.string(), &second);
    MINIKV_CHECK(busy.code() == minikv::StatusCode::kBusy);

    MINIKV_CHECK(first->Close().ok());
    MINIKV_CHECK(minikv::DB::Open({}, dir.string(), &second).ok());

    std::filesystem::remove_all(dir);
    return EXIT_SUCCESS;
}
