#include "minikv/status.h"

namespace minikv {

std::string Status::ToString() const {
    if (ok()) {
        return "OK";
    }
    std::string prefix;
    switch (code_) {
        case StatusCode::kOk: prefix = "OK"; break;
        case StatusCode::kNotFound: prefix = "NotFound"; break;
        case StatusCode::kInvalidArgument: prefix = "InvalidArgument"; break;
        case StatusCode::kCorruption: prefix = "Corruption"; break;
        case StatusCode::kIOError: prefix = "IOError"; break;
        case StatusCode::kBusy: prefix = "Busy"; break;
        case StatusCode::kNoSpace: prefix = "NoSpace"; break;
        case StatusCode::kShutdown: prefix = "Shutdown"; break;
        case StatusCode::kInternal: prefix = "Internal"; break;
    }
    return message_.empty() ? prefix : prefix + ": " + message_;
}

}  // namespace minikv
