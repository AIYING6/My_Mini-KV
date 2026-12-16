#include "minikv/tcp_protocol.h"
#include "test_support.h"

int main() {
    minikv::TcpCommand command;
    MINIKV_CHECK(minikv::ParseTcpCommand("PUT a b", &command).ok());
    MINIKV_CHECK(command.type == minikv::TcpCommandType::Put);
    MINIKV_CHECK(minikv::ParseTcpCommand("SCAN a z", &command).ok());
    MINIKV_CHECK(command.type == minikv::TcpCommandType::Scan);
    MINIKV_CHECK(minikv::ParseTcpCommand("SCAN_REVERSE a z", &command).ok());
    MINIKV_CHECK(command.type == minikv::TcpCommandType::ScanReverse);
    MINIKV_CHECK(command.args.size() == 2U);
    MINIKV_CHECK(command.args[0] == "a" && command.args[1] == "z");
    MINIKV_CHECK(!minikv::ParseTcpCommand("SCAN_REVERSE only", &command).ok());
    MINIKV_CHECK(minikv::ParseTcpCommand("HEALTH", &command).ok());
    MINIKV_CHECK(command.type == minikv::TcpCommandType::Health);
    MINIKV_CHECK(minikv::ParseTcpCommand("STATS", &command).ok());
    MINIKV_CHECK(command.type == minikv::TcpCommandType::Stats);
    MINIKV_CHECK(!minikv::ParseTcpCommand("PUT only", &command).ok());
    MINIKV_CHECK(!minikv::ParseTcpCommand("STATS extra", &command).ok());
    return 0;
}
