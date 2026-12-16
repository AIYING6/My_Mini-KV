#include "minikv/coding.h"

namespace minikv::coding {

void PutFixed16(std::string* dst, std::uint16_t value) {
    dst->push_back(static_cast<char>(value & 0xFFU));
    dst->push_back(static_cast<char>((value >> 8U) & 0xFFU));
}

void PutFixed32(std::string* dst, std::uint32_t value) {
    for (unsigned shift = 0U; shift < 32U; shift += 8U) {
        dst->push_back(static_cast<char>((value >> shift) & 0xFFU));
    }
}

void PutFixed64(std::string* dst, std::uint64_t value) {
    for (unsigned shift = 0U; shift < 64U; shift += 8U) {
        dst->push_back(static_cast<char>((value >> shift) & 0xFFU));
    }
}

bool DecodeFixed16(std::string_view input, std::size_t offset,
                   std::uint16_t* value) noexcept {
    if (value == nullptr || offset > input.size() || input.size() - offset < 2U) {
        return false;
    }
    const auto* ptr = reinterpret_cast<const unsigned char*>(input.data() + offset);
    const std::uint16_t low = static_cast<std::uint16_t>(ptr[0]);
    const std::uint16_t high = static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(ptr[1]) << 8U);
    *value = static_cast<std::uint16_t>(low | high);
    return true;
}

bool DecodeFixed32(std::string_view input, std::size_t offset,
                   std::uint32_t* value) noexcept {
    if (value == nullptr || offset > input.size() || input.size() - offset < 4U) {
        return false;
    }
    const auto* ptr = reinterpret_cast<const unsigned char*>(input.data() + offset);
    *value = static_cast<std::uint32_t>(ptr[0]) |
             (static_cast<std::uint32_t>(ptr[1]) << 8U) |
             (static_cast<std::uint32_t>(ptr[2]) << 16U) |
             (static_cast<std::uint32_t>(ptr[3]) << 24U);
    return true;
}

bool DecodeFixed64(std::string_view input, std::size_t offset,
                   std::uint64_t* value) noexcept {
    if (value == nullptr || offset > input.size() || input.size() - offset < 8U) {
        return false;
    }
    std::uint64_t result = 0U;
    for (unsigned i = 0U; i < 8U; ++i) {
        result |= static_cast<std::uint64_t>(
                      static_cast<unsigned char>(input[offset + i]))
                  << (i * 8U);
    }
    *value = result;
    return true;
}

void PutLengthPrefixed(std::string* dst, std::string_view value) {
    PutFixed32(dst, static_cast<std::uint32_t>(value.size()));
    dst->append(value);
}

Status ReadLengthPrefixed(std::string_view input, std::size_t* offset,
                          std::string_view* value) {
    if (offset == nullptr || value == nullptr) {
        return Status::InvalidArgument("offset/value must not be null");
    }
    std::uint32_t length = 0U;
    if (!DecodeFixed32(input, *offset, &length)) {
        return Status::Corruption("truncated length prefix");
    }
    *offset += 4U;
    if (*offset > input.size() || input.size() - *offset < length) {
        return Status::Corruption("truncated length-prefixed payload");
    }
    *value = input.substr(*offset, length);
    *offset += length;
    return Status::Ok();
}

}  // namespace minikv::coding
