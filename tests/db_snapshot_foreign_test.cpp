#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>

#include "minikv/db.h"
#include "test_support.h"

int main() {
    const auto dir1 = MakeTempDir("snapshot_owner_a");
    const auto dir2 = MakeTempDir("snapshot_owner_b");
    minikv::DBOptions options;
    std::unique_ptr<minikv::DB> a;
    std::unique_ptr<minikv::DB> b;
    MINIKV_CHECK(minikv::DB::Open(options, dir1.string(), &a).ok());
    MINIKV_CHECK(minikv::DB::Open(options, dir2.string(), &b).ok());
    MINIKV_CHECK(a->Put("k", "a").ok());
    MINIKV_CHECK(b->Put("k", "b").ok());
    auto snapshot = a->GetSnapshot();
    MINIKV_CHECK(snapshot != nullptr);

    std::string value;
    const auto status = b->Get("k", &value, *snapshot);
    MINIKV_CHECK(status.code() == minikv::StatusCode::kInvalidArgument);

    std::filesystem::remove_all(dir1);
    std::filesystem::remove_all(dir2);
    return EXIT_SUCCESS;
}
