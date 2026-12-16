#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "minikv/status.h"

namespace minikv {

class BloomFilter final {
 public:
  explicit BloomFilter(std::size_t bits_per_key = 10U);
  [[nodiscard]] std::string Build(const std::vector<std::string>& keys) const;
  [[nodiscard]] bool MayContain(std::string_view encoded, std::string_view key) const;
  [[nodiscard]] std::size_t bits_per_key() const noexcept { return bits_per_key_; }

 private:
  static std::uint32_t Hash(std::string_view key) noexcept;
  std::size_t bits_per_key_{10U};
  std::uint32_t probes_{7U};
};

Status WriteBloomFileAtomic(const std::string& path,
                            const std::vector<std::string>& keys,
                            std::size_t bits_per_key);
Status ReadBloomFile(const std::string& path, std::string* encoded);

}  // namespace minikv
