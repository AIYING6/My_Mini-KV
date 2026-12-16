#include "minikv/snapshot.h"

namespace minikv {

Snapshot::~Snapshot() {
    if (registry_ != nullptr) {
        registry_->Release(sequence_);
    }
}

std::shared_ptr<const Snapshot> SnapshotRegistry::Acquire(
    std::uint64_t sequence) {
    {
        std::lock_guard lock(mutex_);
        sequences_.insert(sequence);
    }
    return std::shared_ptr<const Snapshot>(
        new Snapshot(shared_from_this(), sequence));
}

void SnapshotRegistry::Release(std::uint64_t sequence) {
    std::lock_guard lock(mutex_);
    const auto found = sequences_.find(sequence);
    if (found != sequences_.end()) {
        sequences_.erase(found);
    }
}

std::optional<std::uint64_t> SnapshotRegistry::Oldest() const {
    std::lock_guard lock(mutex_);
    if (sequences_.empty()) {
        return std::nullopt;
    }
    return *sequences_.begin();
}

std::size_t SnapshotRegistry::size() const {
    std::lock_guard lock(mutex_);
    return sequences_.size();
}

}  // namespace minikv
