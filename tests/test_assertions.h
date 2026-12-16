#pragma once

// Shared assertion layer for all unit tests.
//
// Design goals:
//   * Zero external dependency (no doctest/gtest download), header-only.
//   * Print expected vs. actual values instead of only the expression text.
//   * Keep running after a failed check so one run exposes as many problems as
//     possible; the test binary still exits non-zero through TEST_MAIN.
//   * Provide a TEST_CASE registry so a multi-scenario file reads as a list of
//     named cases rather than one long main().
//
// Sub-project headers keep their legacy `<PROJECT>_CHECK` macros (which still
// early-return) for backward compatibility with existing tests.

#include <cstdlib>
#include <exception>
#include <functional>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace testutil {

struct Registry {
    struct Entry {
        const char* name;
        std::function<bool()> body;
    };
    std::vector<Entry> cases;
    std::size_t failed_checks{0};
    std::size_t passed_checks{0};
    bool abort_current{false};
};

// Inline variable => one instance per binary even if the header is included
// from several translation units.
inline Registry& registry() {
    static Registry instance;
    return instance;
}

inline void record_failure(const char* file, int line, std::string_view what) {
    ++registry().failed_checks;
    std::cerr << "  [FAIL] " << file << ':' << line << "  " << what << '\n';
}

inline void record_success() { ++registry().passed_checks; }

// Fallback for types without operator<<: print "<unprintable>".
template <class T, class = void>
struct IsStreamable : std::false_type {};
template <class T>
struct IsStreamable<T, std::void_t<decltype(std::declval<std::ostream&>()
                                                << std::declval<const T&>())>>
    : std::true_type {};

template <class T>
std::string stringify(const T& value) {
    if constexpr (IsStreamable<T>::value) {
        std::ostringstream out;
        out << value;
        return out.str();
    } else {
        return "<unprintable>";
    }
}

inline std::string stringify(std::string_view value) {
    return '"' + std::string(value) + '"';
}
inline std::string stringify(const char* value) {
    return value ? '"' + std::string(value) + '"' : "nullptr";
}
inline std::string stringify(bool value) { return value ? "true" : "false"; }

}  // namespace testutil

// ---------------------------------------------------------------------------
// Public macros
// ---------------------------------------------------------------------------

// Equality with value printing: TEST_EXPECT_EQ(a.StatusCode(), StatusCode::kOk)
#define TEST_EXPECT_EQ(actual, expected)                                              \
    do {                                                                                   \
        const auto& test_actual_ = (actual);                                          \
        const auto& test_expected_ = (expected);                                      \
        if (test_actual_ == test_expected_) {                                    \
            ::testutil::record_success();                                           \
        } else {                                                                           \
            std::ostringstream test_what_;                                            \
            test_what_ << "EXPECT_EQ failed\n"                                        \
                            << "    expected: "                                            \
                            << ::testutil::stringify(test_expected_) << '\n'   \
                            << "    actual:   "                                            \
                            << ::testutil::stringify(test_actual_) << '\n'     \
                            << "    expr:     " #actual " == " #expected;                  \
            ::testutil::record_failure(__FILE__, __LINE__, test_what_.str());  \
        }                                                                                  \
    } while (false)

#define TEST_EXPECT_NE(actual, unexpected)                                            \
    do {                                                                                   \
        const auto& test_actual_ = (actual);                                          \
        const auto& test_unexpected_ = (unexpected);                                  \
        if (!(test_actual_ == test_unexpected_)) {                               \
            ::testutil::record_success();                                           \
        } else {                                                                           \
            std::ostringstream test_what_;                                            \
            test_what_ << "EXPECT_NE failed\n"                                        \
                            << "    both are: "                                            \
                            << ::testutil::stringify(test_actual_) << '\n'     \
                            << "    expr:      " #actual " != " #unexpected;               \
            ::testutil::record_failure(__FILE__, __LINE__, test_what_.str());  \
        }                                                                                  \
    } while (false)

#define TEST_EXPECT_TRUE(expr)                                                       \
    do {                                                                                   \
        if ((expr)) {                                                                      \
            ::testutil::record_success();                                           \
        } else {                                                                           \
            ::testutil::record_failure(__FILE__, __LINE__,                          \
                                             "EXPECT_TRUE failed: " #expr);               \
        }                                                                                  \
    } while (false)

#define TEST_EXPECT_FALSE(expr)                                                      \
    do {                                                                                   \
        if (!(expr)) {                                                                     \
            ::testutil::record_success();                                           \
        } else {                                                                           \
            ::testutil::record_failure(__FILE__, __LINE__,                          \
                                             "EXPECT_FALSE failed: " #expr);              \
        }                                                                                  \
    } while (false)

#define TEST_EXPECT_LT(a, b)                                                         \
    do {                                                                                   \
        const auto& test_a_ = (a);                                                   \
        const auto& test_b_ = (b);                                                   \
        if (test_a_ < test_b_) {                                                 \
            ::testutil::record_success();                                           \
        } else {                                                                           \
            std::ostringstream test_what_;                                            \
            test_what_ << "EXPECT_LT failed\n"                                        \
                            << "    expected: " #a " < " #b "\n"                           \
                            << "    actual:   "                                            \
                            << ::testutil::stringify(test_a_) << " vs "        \
                            << ::testutil::stringify(test_b_);                 \
            ::testutil::record_failure(__FILE__, __LINE__, test_what_.str());  \
        }                                                                                  \
    } while (false)

#define TEST_EXPECT_THROW(expr, ExceptionType)                                       \
    do {                                                                                   \
        bool test_threw_ = false;                                                     \
        try {                                                                              \
            (void)(expr);                                                                  \
        } catch (const ExceptionType&) {                                                   \
            test_threw_ = true;                                                       \
        } catch (...) {                                                                    \
            ::testutil::record_failure(                                             \
                __FILE__, __LINE__,                                                        \
                "EXPECT_THROW failed: " #expr " threw a different exception type");        \
            break;                                                                         \
        }                                                                                  \
        if (test_threw_) {                                                            \
            ::testutil::record_success();                                           \
        } else {                                                                           \
            ::testutil::record_failure(                                             \
                __FILE__, __LINE__, "EXPECT_THROW failed: " #expr " did not throw");       \
        }                                                                                  \
    } while (false)

// Register a named case. Usage:
//   TEST_CASE("deadline produces DEADLINE_EXCEEDED") { ... }
// Three-level indirection: __LINE__ is expanded when it flows through the
// middle macro, *before* the innermost macro pastes it into an identifier.
// With only two levels GCC keeps `line` as the literal token __LINE__ inside
// the ## operand, so every case collides on test_case___LINE__.
#define TEST_CASE_IMPL(name, line)                                               \
    static void test_case_##line();                                                   \
    static const bool test_registered_##line =                                        \
        (::testutil::registry().cases.push_back(                                    \
             {name, [] { test_case_##line(); return true; }}),                        \
         true);                                                                            \
    static void test_case_##line()

#define TEST_CASE_I(name, line) TEST_CASE_IMPL(name, line)
#define TEST_CASE(name) TEST_CASE_I(name, __LINE__)

// Define main() for a test binary built from TEST_CASE registrations.
#define TEST_MAIN()                                                              \
    int main() {                                                                           \
        int failed_cases = 0;                                                              \
        for (const auto& entry : ::testutil::registry().cases) {                    \
            const auto before = ::testutil::registry().failed_checks;               \
            std::cout << "[ RUN      ] " << entry.name << '\n';                            \
            try {                                                                          \
                entry.body();                                                              \
            } catch (const std::exception& error) {                                        \
                ++::testutil::registry().failed_checks;                             \
                std::cerr << "  [EXCEPTION] " << error.what() << '\n';                     \
            } catch (...) {                                                                \
                ++::testutil::registry().failed_checks;                             \
                std::cerr << "  [EXCEPTION] unknown exception\n";                           \
            }                                                                              \
            if (::testutil::registry().failed_checks != before) {                   \
                ++failed_cases;                                                            \
                std::cout << "[     FAIL ] " << entry.name << '\n';                        \
            } else {                                                                       \
                std::cout << "[       OK ] " << entry.name << '\n';                        \
            }                                                                              \
        }                                                                                  \
        const auto& reg = ::testutil::registry();                                   \
        std::cout << (reg.cases.size() - failed_cases) << '/' << reg.cases.size()           \
                  << " cases passed, " << reg.passed_checks << " checks passed, "           \
                  << reg.failed_checks << " failed\n";                                     \
        return (failed_cases == 0 && reg.failed_checks == 0) ? EXIT_SUCCESS : EXIT_FAILURE; \
    }

// Backward-compatible early-return check (same semantics as the legacy macros).
#define TEST_CHECK(condition)                                                         \
    do {                                                                                   \
        if (!(condition)) {                                                                \
            std::cerr << "CHECK failed: " #condition << " at " << __FILE__ << ':'          \
                      << __LINE__ << '\n';                                                 \
            return EXIT_FAILURE;                                                           \
        }                                                                                  \
    } while (false)
