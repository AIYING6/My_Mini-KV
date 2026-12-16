#include "minikv/fault_injection.h"

#include <csignal>
#include <cstdlib>
#include <string>

namespace minikv {

FaultInjector& FaultInjector::Instance() {
    static FaultInjector x;
    return x;
}

void FaultInjector::Enable(std::string p) {
    std::lock_guard l(mutex_);
    points_.insert(std::move(p));
}

void FaultInjector::Disable(std::string_view p) {
    std::lock_guard l(mutex_);
    points_.erase(std::string(p));
}

void FaultInjector::Clear() {
    std::lock_guard l(mutex_);
    points_.clear();
}

bool FaultInjector::Enabled(std::string_view p) const {
    std::lock_guard l(mutex_);
    return points_.contains(std::string(p));
}

Status FaultInjector::Check(std::string_view p) const {
    return Enabled(p) ? Status::IOError("injected fault at " + std::string(p))
                      : Status::Ok();
}

void MaybeCrashAt(std::string_view point) {
    const char* configured = std::getenv("MINIKV_CRASH_POINT");
    if (configured == nullptr || point != configured) {
        return;
    }
    // SIGKILL intentionally bypasses destructors, Close(), background drain,
    // and userspace cleanup. This is a process-crash test, not a graceful stop.
    std::raise(SIGKILL);
    std::_Exit(137);
}

}  // namespace minikv
