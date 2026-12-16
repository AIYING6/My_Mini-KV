#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <set>

namespace minikv {

class SnapshotRegistry;
class DB;

/**
 * Snapshot 是一个只读时间视图：只允许看见 sequence <= snapshot.sequence() 的版本。
 * Snapshot 不跨进程持久化；对象析构时会自动从 Registry 注销。
 */
class Snapshot final {
  public:
    ~Snapshot();
    Snapshot(const Snapshot&) = delete;
    Snapshot& operator=(const Snapshot&) = delete;

    [[nodiscard]] std::uint64_t sequence() const noexcept { return sequence_; }

  private:
    friend class SnapshotRegistry;
    friend class DB;
    Snapshot(std::shared_ptr<SnapshotRegistry> registry, std::uint64_t sequence)
        : registry_(std::move(registry)), sequence_(sequence) {}

    [[nodiscard]] bool BelongsTo(const SnapshotRegistry* registry) const noexcept {
        return registry_.get() == registry;
    }

    std::shared_ptr<SnapshotRegistry> registry_;
    std::uint64_t sequence_{0U};
};

class SnapshotRegistry final
    : public std::enable_shared_from_this<SnapshotRegistry> {
  public:
    [[nodiscard]] std::shared_ptr<const Snapshot> Acquire(std::uint64_t sequence);
    void Release(std::uint64_t sequence);

    [[nodiscard]] std::optional<std::uint64_t> Oldest() const;
    [[nodiscard]] std::size_t size() const;

  private:
    mutable std::mutex mutex_;
    std::multiset<std::uint64_t> sequences_;
};

}  // namespace minikv
