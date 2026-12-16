#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "minikv/crc32c.h"
#include "test_support.h"

namespace {

// Reference bitwise CRC32C. Deliberately naive so the table-driven
// implementation in crc32c.cpp is checked against the textbook definition.
std::uint32_t ReferenceCrc32c(std::string_view data) noexcept {
    constexpr std::uint32_t kPolynomial = 0x82F63B78U;
    std::uint32_t crc = 0xFFFFFFFFU;
    for (const char raw_byte : data) {
        crc ^= static_cast<std::uint32_t>(static_cast<unsigned char>(raw_byte));
        for (int bit = 0; bit < 8; ++bit) {
            const std::uint32_t mask = 0U - (crc & 1U);
            crc = (crc >> 1U) ^ (kPolynomial & mask);
        }
    }
    return ~crc;
}

}  // namespace

int main() {
    // ---- 1. Known vectors (cross-checked against the bitwise reference) ----
    // 32 bytes 00..1f -> 0x46dd794e ; 32 bytes of 0xff -> 0x62a8ab43 ;
    // 32 bytes incrementing from 0x80 -> 0xd55d4c91 ; 32 bytes decrementing
    // from 0x7f -> 0x3d64d178. These exercise the 8-byte main loop four times
    // per buffer with distinct byte patterns.
    MINIKV_CHECK(minikv::Crc32c("") == 0U);
    MINIKV_CHECK(minikv::Crc32c("123456789") == 0xE3069283U);
    MINIKV_CHECK(minikv::Crc32c("abc") != minikv::Crc32c("abd"));

    std::array<unsigned char, 32> buf{};
    for (std::size_t i = 0; i < 32U; ++i) {
        buf[i] = static_cast<unsigned char>(i);
    }
    MINIKV_CHECK(minikv::Crc32c(std::string_view(reinterpret_cast<const char*>(buf.data()),
                                                buf.size())) == 0x46DD794EU);

    buf.fill(0xFFU);
    MINIKV_CHECK(minikv::Crc32c(std::string_view(reinterpret_cast<const char*>(buf.data()),
                                                buf.size())) == 0x62A8AB43U);

    for (std::size_t i = 0; i < 32U; ++i) {
        buf[i] = static_cast<unsigned char>(0x80U + i);
    }
    MINIKV_CHECK(minikv::Crc32c(std::string_view(reinterpret_cast<const char*>(buf.data()),
                                                buf.size())) == 0xD55D4C91U);

    for (std::size_t i = 0; i < 32U; ++i) {
        buf[i] = static_cast<unsigned char>(0x7FU - i);
    }
    MINIKV_CHECK(minikv::Crc32c(std::string_view(reinterpret_cast<const char*>(buf.data()),
                                                buf.size())) == 0x3D64D178U);

    // ---- 2. Every length 0..40 matches the bitwise reference ----
    // This walks every branch: alignment prologue, 8-byte main loop, tail.
    {
        std::string payload;
        for (int i = 0; i < 40; ++i) {
            payload.push_back(static_cast<char>((i * 37 + 11) & 0xFF));
            MINIKV_CHECK(minikv::Crc32c(payload) == ReferenceCrc32c(payload));
        }
    }

    // ---- 3. Start-address alignment independence ----
    // The same 40 bytes placed at every byte offset 0..7 inside a buffer
    // must yield the same CRC; the alignment prologue must be transparent.
    {
        std::string content(40U, '\0');
        for (std::size_t i = 0; i < content.size(); ++i) {
            content[i] = static_cast<char>((i * 91 + 5) & 0xFF);
        }
        const std::uint32_t expected = ReferenceCrc32c(content);
        std::vector<unsigned char> storage(64U);
        for (std::size_t shift = 0U; shift < 8U; ++shift) {
            std::memcpy(storage.data() + shift, content.data(), content.size());
            const std::string_view shifted(
                reinterpret_cast<const char*>(storage.data()) + shift, content.size());
            MINIKV_CHECK(minikv::Crc32c(shifted) == expected);
        }
    }

    // ---- 4. Large buffer (several MiB) still matches the reference ----
    {
        std::string big(3U * 1024U * 1024U + 7U, '\0');
        for (std::size_t i = 0; i < big.size(); ++i) {
            big[i] = static_cast<char>((i * 31 + i / 251) & 0xFF);
        }
        MINIKV_CHECK(minikv::Crc32c(big) == ReferenceCrc32c(big));
    }

    // ---- 5. Sensitivity: a single flipped bit anywhere changes the CRC ----
    {
        std::string data(100U, 'x');
        const std::uint32_t baseline = minikv::Crc32c(data);
        for (const std::size_t index : {0U, 1U, 7U, 8U, 9U, 63U, 64U, 99U}) {
            std::string copy = data;
            copy[index] = static_cast<char>(copy[index] ^ 0x01);
            MINIKV_CHECK(minikv::Crc32c(copy) != baseline);
        }
    }

    return EXIT_SUCCESS;
}
