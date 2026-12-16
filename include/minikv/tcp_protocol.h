#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "minikv/status.h"

namespace minikv {

enum class TcpCommandType {
    Put,
    Get,
    Delete,
    Scan,
    ScanReverse,
    Ping,
    Health,
    Stats,
    Quit,
};

struct TcpCommand {
    TcpCommandType type;
    std::vector<std::string> args;
};

Status ParseTcpCommand(std::string_view line, TcpCommand* out);
std::string EncodeTcpOk(std::string_view payload = {});
std::string EncodeTcpError(const Status& status);

}  // namespace minikv
