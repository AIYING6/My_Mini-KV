#pragma once

// Backward-compatible MiniKV test support. New tests should prefer the
// TEST_EXPECT_* / TEST_CASE macros from the shared header:
// they print expected vs. actual values and keep running after a failure.

#include "test_assertions.h"

#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>
#include <unistd.h>

#define MINIKV_CHECK(expr)                                                     \
    do {                                                                       \
        if (!(expr)) {                                                         \
            std::cerr << "CHECK failed: " #expr << " at " << __FILE__ << ':' \
                      << __LINE__ << '\n';                                     \
            return EXIT_FAILURE;                                               \
        }                                                                      \
    } while (false)

inline std::filesystem::path MakeTempDir(std::string_view name) {
    const auto path = std::filesystem::temp_directory_path() /
                      ("minikv_" + std::string(name) + "_" +
                       std::to_string(static_cast<unsigned long long>(::getpid())));
    std::error_code error;
    std::filesystem::remove_all(path, error);
    error.clear();
    std::filesystem::create_directories(path, error);
    return path;
}
