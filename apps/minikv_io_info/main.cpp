#include <iostream>

#include "minikv/file_io.h"

int main() {
    const auto info = minikv::DetectIoBackend();
    std::cout << "selected=" << info.selected << '\n'
              << "io_uring_control_visible=" << (info.io_uring_available ? 1 : 0)
              << '\n'
              << "note=" << info.note << '\n';
    return 0;
}
