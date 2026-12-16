#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>

#include "minikv/db.h"
#include "test_support.h"

int main() {
    const auto dir = MakeTempDir("db_orphan_cleanup");
    minikv::DBOptions options;
    {
        std::unique_ptr<minikv::DB> db;
        MINIKV_CHECK(minikv::DB::Open(options, dir.string(), &db).ok());
        MINIKV_CHECK(db->Put("live", "value").ok());
        MINIKV_CHECK(db->Flush().ok());
        MINIKV_CHECK(db->Close().ok());
    }

    const auto orphan_sst = dir / "999999.sst";
    const auto orphan_bloom = dir / "999999.sst.bloom";
    const auto stale_sst_tmp = dir / "888888.sst.tmp";
    const auto stale_bloom_tmp = dir / "777777.sst.bloom.tmp";
    for (const auto& path : {orphan_sst, orphan_bloom, stale_sst_tmp, stale_bloom_tmp}) {
        std::ofstream output(path, std::ios::binary);
        output << "orphan";
    }

    std::unique_ptr<minikv::DB> reopened;
    MINIKV_CHECK(minikv::DB::Open(options, dir.string(), &reopened).ok());
    MINIKV_CHECK(!std::filesystem::exists(orphan_sst));
    MINIKV_CHECK(!std::filesystem::exists(orphan_bloom));
    MINIKV_CHECK(!std::filesystem::exists(stale_sst_tmp));
    MINIKV_CHECK(!std::filesystem::exists(stale_bloom_tmp));
    std::string value;
    MINIKV_CHECK(reopened->Get("live", &value).ok());
    MINIKV_CHECK(value == "value");
    MINIKV_CHECK(reopened->Close().ok());
    std::filesystem::remove_all(dir);
    return EXIT_SUCCESS;
}
