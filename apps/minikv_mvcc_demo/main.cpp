#include <filesystem>
#include <iostream>
#include <memory>
#include <string>

#include "minikv/db.h"

int main(int argc, char** argv) {
    const std::string directory = argc > 1 ? argv[1] : "/tmp/minikv-mvcc-demo";
    std::error_code ec;
    std::filesystem::remove_all(directory, ec);

    minikv::DBOptions options;
    options.l0_compaction_trigger = 100U;
    std::unique_ptr<minikv::DB> db;
    auto status = minikv::DB::Open(options, directory, &db);
    if (!status.ok()) {
        std::cerr << status.ToString() << '\n';
        return 1;
    }

    (void)db->Put("user:1", "Alice-v1");
    (void)db->Put("city", "Shanghai");
    (void)db->Flush();
    auto snapshot = db->GetSnapshot();
    if (snapshot == nullptr) {
        std::cerr << "snapshot acquire failed\n";
        return 1;
    }
    std::cout << "snapshot_sequence=" << snapshot->sequence() << '\n';

    (void)db->Put("user:1", "Alice-v2");
    (void)db->Delete("city");
    (void)db->Put("new-key", "only-current");
    (void)db->Flush();
    (void)db->Compact();

    std::string value;
    status = db->Get("user:1", &value);
    std::cout << "current user:1=" << (status.ok() ? value : status.ToString()) << '\n';
    status = db->Get("user:1", &value, *snapshot);
    std::cout << "snapshot user:1=" << (status.ok() ? value : status.ToString()) << '\n';
    status = db->Get("city", &value);
    std::cout << "current city=" << (status.ok() ? value : "<not-found>") << '\n';
    status = db->Get("city", &value, *snapshot);
    std::cout << "snapshot city=" << (status.ok() ? value : status.ToString()) << '\n';
    std::cout << "active_snapshots=" << db->active_snapshot_count() << '\n';
    snapshot.reset();
    (void)db->Compact();
    std::cout << "active_snapshots_after_release=" << db->active_snapshot_count() << '\n';
    return 0;
}
