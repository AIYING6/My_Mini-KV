#include <filesystem>
#include <memory>

#include "minikv/db.h"
#include "minikv/fault_injection.h"
#include "test_support.h"

int main() {
    const auto directory = MakeTempDir("fault_injection_db");
    minikv::DBOptions options;
    options.group_commit_delay_us = 0;

    std::unique_ptr<minikv::DB> db;
    MINIKV_CHECK(minikv::DB::Open(options, directory.string(), &db).ok());
    MINIKV_CHECK(db->Put("k", "v").ok());

    auto& injector = minikv::FaultInjector::Instance();
    injector.Enable("before_manifest_save");
    const auto status = db->Flush();
    MINIKV_CHECK(!status.ok());
    MINIKV_CHECK(!db->background_status().ok());
    injector.Clear();

    (void)db->Close();
    std::filesystem::remove_all(directory);
    return 0;
}
