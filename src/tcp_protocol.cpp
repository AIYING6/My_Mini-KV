#include "minikv/tcp_protocol.h"

#include <sstream>

namespace minikv {

Status ParseTcpCommand(std::string_view line, TcpCommand* out) {
    if (out == nullptr) {
        return Status::InvalidArgument("out is null");
    }

    std::istringstream input{std::string(line)};
    std::string command;
    input >> command;

    out->args.clear();
    std::string argument;
    while (input >> argument) {
        out->args.push_back(std::move(argument));
    }

    if (command == "PUT" && out->args.size() == 2U) {
        out->type = TcpCommandType::Put;
    } else if (command == "GET" && out->args.size() == 1U) {
        out->type = TcpCommandType::Get;
    } else if (command == "DELETE" && out->args.size() == 1U) {
        out->type = TcpCommandType::Delete;
    } else if (command == "SCAN" && out->args.size() == 2U) {
        out->type = TcpCommandType::Scan;
    } else if (command == "SCAN_REVERSE" && out->args.size() == 2U) {
        out->type = TcpCommandType::ScanReverse;
    } else if (command == "PING" && out->args.empty()) {
        out->type = TcpCommandType::Ping;
    } else if (command == "HEALTH" && out->args.empty()) {
        out->type = TcpCommandType::Health;
    } else if (command == "STATS" && out->args.empty()) {
        out->type = TcpCommandType::Stats;
    } else if (command == "QUIT" && out->args.empty()) {
        out->type = TcpCommandType::Quit;
    } else {
        return Status::InvalidArgument("bad TCP command");
    }
    return Status::Ok();
}

std::string EncodeTcpOk(std::string_view payload) {
    return payload.empty() ? "OK\n" : "OK " + std::string(payload) + "\n";
}

std::string EncodeTcpError(const Status& status) {
    return "ERR " + status.ToString() + "\n";
}

}  // namespace minikv
