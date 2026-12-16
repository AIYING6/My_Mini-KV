#include "minikv/bloom_filter.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <fcntl.h>
#include <string_view>
#include <unistd.h>

#include "minikv/coding.h"
#include "minikv/crc32c.h"
#include "minikv/file_io.h"

namespace minikv {
namespace {
namespace fs = std::filesystem;

constexpr std::uint32_t kMagic = 0x314D4C42U;  // BLM1
constexpr std::uint32_t kVersion = 1U;
constexpr std::size_t kHeaderBytes = 12U;

Status ErrnoStatus(std::string_view operation, const std::string& path) {
    const int error = errno;
    if (error == ENOSPC) {
        return Status::NoSpace(std::string(operation) + " " + path + ": " +
                               std::strerror(error));
    }
    return Status::IOError(std::string(operation) + " " + path + ": " +
                           std::strerror(error));
}

}  // namespace

BloomFilter::BloomFilter(std::size_t bits_per_key)
    : bits_per_key_(std::max<std::size_t>(1U, bits_per_key)) {
    probes_ = static_cast<std::uint32_t>(
        std::clamp(static_cast<double>(bits_per_key_) * 0.69, 1.0, 30.0));
}

std::uint32_t BloomFilter::Hash(std::string_view key) noexcept {
    std::uint32_t hash = 2166136261U;
    for (const char raw : key) {
        const auto byte = static_cast<unsigned char>(raw);
        hash ^= static_cast<std::uint32_t>(byte);
        hash *= 16777619U;
    }
    return hash;
}

std::string BloomFilter::Build(const std::vector<std::string>& keys) const {
    std::size_t bits = std::max<std::size_t>(64U, keys.size() * bits_per_key_);
    const std::size_t bytes = (bits + 7U) / 8U;
    bits = bytes * 8U;

    std::string output;
    coding::PutFixed32(&output, static_cast<std::uint32_t>(bits));
    coding::PutFixed32(&output, probes_);
    output.resize(8U + bytes, '\0');
    auto* data = reinterpret_cast<unsigned char*>(output.data() + 8U);

    for (const auto& key : keys) {
        std::uint32_t hash = Hash(key);
        const std::uint32_t delta = (hash >> 17U) | (hash << 15U);
        for (std::uint32_t probe = 0U; probe < probes_; ++probe) {
            const std::size_t bit = hash % bits;
            data[bit / 8U] |= static_cast<unsigned char>(1U << (bit % 8U));
            hash += delta;
        }
    }
    return output;
}

bool BloomFilter::MayContain(std::string_view encoded, std::string_view key) const {
    std::uint32_t bits = 0U;
    std::uint32_t probes = 0U;
    if (encoded.size() < 8U ||
        !coding::DecodeFixed32(encoded, 0U, &bits) ||
        !coding::DecodeFixed32(encoded, 4U, &probes) || bits == 0U ||
        probes == 0U || probes > 30U) {
        return true;
    }

    const std::size_t bytes = (static_cast<std::size_t>(bits) + 7U) / 8U;
    if (encoded.size() != 8U + bytes) {
        return true;
    }

    const auto* data =
        reinterpret_cast<const unsigned char*>(encoded.data() + 8U);
    std::uint32_t hash = Hash(key);
    const std::uint32_t delta = (hash >> 17U) | (hash << 15U);
    for (std::uint32_t probe = 0U; probe < probes; ++probe) {
        const std::size_t bit = hash % bits;
        if ((data[bit / 8U] &
             static_cast<unsigned char>(1U << (bit % 8U))) == 0U) {
            return false;
        }
        hash += delta;
    }
    return true;
}

Status WriteBloomFileAtomic(const std::string& path,
                            const std::vector<std::string>& keys,
                            std::size_t bits_per_key) {
    const BloomFilter bloom(bits_per_key);
    const std::string filter = bloom.Build(keys);

    std::string bytes;
    coding::PutFixed32(&bytes, kMagic);
    coding::PutFixed32(&bytes, kVersion);
    coding::PutFixed32(&bytes, static_cast<std::uint32_t>(filter.size()));
    bytes += filter;
    coding::PutFixed32(&bytes, Crc32c(bytes));

    const fs::path final(path);
    const fs::path temporary = path + ".tmp";
    std::error_code error;
    fs::remove(temporary, error);

    const int fd = ::open(temporary.c_str(), O_CREAT | O_TRUNC | O_WRONLY | O_CLOEXEC,
                          0644);
    if (fd < 0) {
        return ErrnoStatus("open", temporary.string());
    }

    Status status = WriteAll(fd, bytes, temporary.string());
    if (status.ok()) {
        status = SyncFile(fd, temporary.string());
    }
    if (::close(fd) != 0 && status.ok()) {
        status = ErrnoStatus("close", temporary.string());
    }
    if (!status.ok()) {
        return status;
    }
    if (::rename(temporary.c_str(), final.c_str()) != 0) {
        return ErrnoStatus("rename", path);
    }
    return SyncDirectory(final.parent_path().string());
}

Status ReadBloomFile(const std::string& path, std::string* encoded) {
    if (encoded == nullptr) {
        return Status::InvalidArgument("bloom output must not be null");
    }

    errno = 0;
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        if (errno == ENOENT) {
            encoded->clear();
            return Status::Ok();
        }
        return Status::IOError("failed to open bloom file: " + path);
    }

    const std::string bytes((std::istreambuf_iterator<char>(input)), {});
    if (bytes.size() < 16U) {
        return Status::Corruption("Bloom file too small");
    }

    std::uint32_t magic = 0U;
    std::uint32_t version = 0U;
    std::uint32_t size = 0U;
    std::uint32_t crc = 0U;
    const bool valid =
        coding::DecodeFixed32(bytes, 0U, &magic) &&
        coding::DecodeFixed32(bytes, 4U, &version) &&
        coding::DecodeFixed32(bytes, 8U, &size) && magic == kMagic &&
        version == kVersion && bytes.size() == 12ULL + size + 4ULL &&
        coding::DecodeFixed32(bytes, bytes.size() - 4U, &crc) &&
        Crc32c(std::string_view(bytes).substr(0U, bytes.size() - 4U)) == crc;
    if (!valid) {
        return Status::Corruption("Bloom file checksum/format invalid");
    }

    *encoded = bytes.substr(kHeaderBytes, size);
    return Status::Ok();
}

}  // namespace minikv
