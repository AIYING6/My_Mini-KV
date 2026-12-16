#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "minikv/status.h"

namespace minikv::coding {

void PutFixed16(std::string* dst, std::uint16_t value);
void PutFixed32(std::string* dst, std::uint32_t value);
void PutFixed64(std::string* dst, std::uint64_t value);

[[nodiscard]] bool DecodeFixed16(std::string_view input, std::size_t offset,
                                 std::uint16_t* value) noexcept;
[[nodiscard]] bool DecodeFixed32(std::string_view input, std::size_t offset,
                                 std::uint32_t* value) noexcept;
[[nodiscard]] bool DecodeFixed64(std::string_view input, std::size_t offset,
                                 std::uint64_t* value) noexcept;

void PutLengthPrefixed(std::string* dst, std::string_view value);
[[nodiscard]] Status ReadLengthPrefixed(std::string_view input,
                                        std::size_t* offset,
                                        std::string_view* value);

}  // namespace minikv::coding
