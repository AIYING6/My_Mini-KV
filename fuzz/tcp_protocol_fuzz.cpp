#include <cstddef>
#include <cstdint>
#include <string_view>

#include "minikv/tcp_protocol.h"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    if (size > (1U << 20U)) {
        return 0;
    }
    minikv::TcpCommand command{};
    (void)minikv::ParseTcpCommand(
        std::string_view(reinterpret_cast<const char*>(data), size), &command);
    return 0;
}
