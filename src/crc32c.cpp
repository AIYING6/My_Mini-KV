#include "minikv/crc32c.h"

#include <array>
#include <cstring>

namespace minikv {
namespace {

// CRC32C (Castagnoli, polynomial 0x1EDC6F41 reflected as 0x82F63B78).
//
// This is a slicing-by-8 table implementation: the same bit-exact CRC as a
// bitwise loop, but processing 8 bytes per step by consulting 8 precomputed
// tables. It was chosen over raw SSE4.2 intrinsics for portability (works on
// every x86-64 and AArch64 target this project builds for) while still
// removing the per-bit inner loop from the WAL append and SSTable block
// read/write hot paths. Results are identical to the previous bitwise code.

constexpr std::uint32_t kPolynomial = 0x82F63B78U;

struct CrcTables {
    std::array<std::array<std::uint32_t, 256>, 8> table{};

    constexpr CrcTables() {
        for (std::size_t i = 0U; i < 256U; ++i) {
            std::uint32_t crc = static_cast<std::uint32_t>(i);
            for (int bit = 0; bit < 8; ++bit) {
                crc = (crc >> 1U) ^ (kPolynomial & (0U - (crc & 1U)));
            }
            table[0][i] = crc;
        }
        for (std::size_t i = 0U; i < 256U; ++i) {
            std::uint32_t crc = table[0][i];
            for (std::size_t slice = 1U; slice < 8U; ++slice) {
                crc = table[0][crc & 0xFFU] ^ (crc >> 8U);
                table[slice][i] = crc;
            }
        }
    }
};

constexpr CrcTables kTables{};

}  // namespace

std::uint32_t Crc32c(std::string_view data) noexcept {
    const auto* bytes = reinterpret_cast<const unsigned char*>(data.data());
    std::size_t length = data.size();

    std::uint32_t crc = 0xFFFFFFFFU;

    // Align to a 4-byte boundary so the 4-byte loads below never straddle a
    // cache line unnecessarily on alignment-sensitive targets.
    while (length > 0U && (reinterpret_cast<std::uintptr_t>(bytes) & 3U) != 0U) {
        crc = kTables.table[0][(crc ^ *bytes++) & 0xFFU] ^ (crc >> 8U);
        --length;
    }

    while (length >= 8U) {
        std::uint32_t low;
        std::uint32_t high;
        std::memcpy(&low, bytes, 4U);
        std::memcpy(&high, bytes + 4U, 4U);
        crc ^= low;
        const std::uint32_t t0 = kTables.table[7][crc & 0xFFU] ^
                                 kTables.table[6][(crc >> 8U) & 0xFFU] ^
                                 kTables.table[5][(crc >> 16U) & 0xFFU] ^
                                 kTables.table[4][(crc >> 24U) & 0xFFU];
        const std::uint32_t t1 = kTables.table[3][high & 0xFFU] ^
                                 kTables.table[2][(high >> 8U) & 0xFFU] ^
                                 kTables.table[1][(high >> 16U) & 0xFFU] ^
                                 kTables.table[0][(high >> 24U) & 0xFFU];
        crc = t0 ^ t1;
        bytes += 8U;
        length -= 8U;
    }

    while (length > 0U) {
        crc = kTables.table[0][(crc ^ *bytes++) & 0xFFU] ^ (crc >> 8U);
        --length;
    }

    return ~crc;
}

}  // namespace minikv
