#pragma once

#include <mutex>
#include <string>
#include <string_view>
#include <unordered_set>

#include "minikv/status.h"

namespace minikv {

class FaultInjector final {
  public:
    static FaultInjector& Instance();

    void Enable(std::string point);
    void Disable(std::string_view point);
    void Clear();
    [[nodiscard]] bool Enabled(std::string_view point) const;
    Status Check(std::string_view point) const;

  private:
    mutable std::mutex mutex_;
    std::unordered_set<std::string> points_;
};

// Deterministic process-crash injector used by recovery tests. It is disabled
// unless MINIKV_CRASH_POINT exactly matches point.
void MaybeCrashAt(std::string_view point);

}  // namespace minikv
