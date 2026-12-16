#include "minikv/manifest.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <limits>
#include <set>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>

#include "minikv/coding.h"
#include "minikv/crc32c.h"
#include "minikv/file_io.h"

namespace minikv {
namespace {
namespace fs = std::filesystem;
constexpr std::uint32_t kMagic = 0x33464E4DU;  // "MNF3" retained for on-disk format compatibility.
constexpr std::uint32_t kVersion1 = 1U;
constexpr std::uint32_t kVersion2 = 2U;
constexpr std::string_view kManifestName = "MANIFEST-000001";

Status ErrnoStatus(std::string_view op, const std::string& path) {
    const int error = errno;
    if (error == ENOSPC) {
        return Status::NoSpace(std::string(op) + " " + path + ": " +
                               std::strerror(error));
    }
    return Status::IOError(std::string(op) + " " + path + ": " +
                           std::strerror(error));
}

Status AtomicWrite(const fs::path& final, std::string_view payload) {
    const fs::path temp = final.string() + ".tmp";
    std::error_code ec;
    fs::remove(temp, ec);
    const std::string temp_path = temp.string();
    const int fd = ::open(temp_path.c_str(), O_CREAT | O_TRUNC | O_WRONLY | O_CLOEXEC,
                          0644);
    if (fd < 0) {
        return ErrnoStatus("open", temp_path);
    }
    Status status = WriteAll(fd, payload, temp_path);
    if (status.ok()) {
        status = SyncFile(fd, temp_path);
    }
    if (::close(fd) != 0 && status.ok()) {
        status = ErrnoStatus("close", temp_path);
    }
    if (!status.ok()) {
        return status;
    }
    if (::rename(temp_path.c_str(), final.c_str()) != 0) {
        return ErrnoStatus("rename", final.string());
    }
    return SyncDirectory(final.parent_path().string());
}

Status ReadWholeFile(const fs::path& path, std::string* out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return Status::IOError("Failed to open Manifest: " + path.string());
    }
    out->assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    if (!in.eof() && in.fail()) {
        return Status::IOError("Failed to read Manifest: " + path.string());
    }
    return Status::Ok();
}

std::string EncodeV2(const ManifestState& state) {
    std::vector<ManifestTableMeta> tables = state.tables;
    std::sort(tables.begin(), tables.end(), [](const auto& lhs, const auto& rhs) {
        return lhs.file_number < rhs.file_number;
    });

    std::string payload;
    coding::PutFixed32(&payload, kMagic);
    coding::PutFixed32(&payload, kVersion2);
    coding::PutFixed64(&payload, state.next_file_number);
    coding::PutFixed64(&payload, state.last_sequence);
    coding::PutFixed32(&payload, static_cast<std::uint32_t>(tables.size()));
    for (const auto& table : tables) {
        coding::PutFixed64(&payload, table.file_number);
        coding::PutFixed32(&payload, table.level);
        coding::PutFixed64(&payload, table.file_size);
        coding::PutFixed64(&payload, table.smallest_sequence);
        coding::PutFixed64(&payload, table.largest_sequence);
        coding::PutLengthPrefixed(&payload, table.smallest_key);
        coding::PutLengthPrefixed(&payload, table.largest_key);
    }
    coding::PutFixed32(&payload, Crc32c(payload));
    return payload;
}

Status CheckCrc(std::string_view bytes) {
    if (bytes.size() < 4U) {
        return Status::Corruption("Manifest file is too small");
    }
    std::uint32_t expected_crc = 0U;
    if (!coding::DecodeFixed32(bytes, bytes.size() - 4U, &expected_crc) ||
        Crc32c(bytes.substr(0U, bytes.size() - 4U)) != expected_crc) {
        return Status::Corruption("Manifest checksum mismatch");
    }
    return Status::Ok();
}

Status DecodeV1(std::string_view bytes, ManifestState* state) {
    if (bytes.size() < 32U) {
        return Status::Corruption("Manifest V1 file is too small");
    }
    std::uint64_t next_file = 0U;
    std::uint64_t last_sequence = 0U;
    std::uint32_t count = 0U;
    if (!coding::DecodeFixed64(bytes, 8U, &next_file) ||
        !coding::DecodeFixed64(bytes, 16U, &last_sequence) ||
        !coding::DecodeFixed32(bytes, 24U, &count)) {
        return Status::Corruption("Failed to decode Manifest V1 header");
    }
    const std::uint64_t expected_size =
        28ULL + static_cast<std::uint64_t>(count) * 8ULL + 4ULL;
    if (expected_size != bytes.size() || next_file == 0U) {
        return Status::Corruption("Invalid Manifest V1 length/next_file");
    }
    Status crc = CheckCrc(bytes);
    if (!crc.ok()) {
        return crc;
    }
    ManifestState decoded;
    decoded.next_file_number = next_file;
    decoded.last_sequence = last_sequence;
    std::size_t offset = 28U;
    std::uint64_t previous = 0U;
    for (std::uint32_t i = 0U; i < count; ++i) {
        std::uint64_t file_number = 0U;
        if (!coding::DecodeFixed64(bytes, offset, &file_number) || file_number == 0U ||
            file_number <= previous) {
            return Status::Corruption("Invalid Manifest V1 table file number");
        }
        decoded.tables.push_back(ManifestTableMeta{file_number, 0U, 0U, 0U, 0U, "", ""});
        previous = file_number;
        offset += 8U;
    }
    *state = std::move(decoded);
    return Status::Ok();
}

Status DecodeV2(std::string_view bytes, ManifestState* state) {
    if (bytes.size() < 32U) {
        return Status::Corruption("Manifest V2 file is too small");
    }
    Status crc = CheckCrc(bytes);
    if (!crc.ok()) {
        return crc;
    }

    std::uint64_t next_file = 0U;
    std::uint64_t last_sequence = 0U;
    std::uint32_t count = 0U;
    if (!coding::DecodeFixed64(bytes, 8U, &next_file) ||
        !coding::DecodeFixed64(bytes, 16U, &last_sequence) ||
        !coding::DecodeFixed32(bytes, 24U, &count) || next_file == 0U) {
        return Status::Corruption("Invalid Manifest V2 header");
    }

    ManifestState decoded;
    decoded.next_file_number = next_file;
    decoded.last_sequence = last_sequence;
    decoded.tables.reserve(count);
    std::set<std::uint64_t> seen;
    std::size_t offset = 28U;
    const std::size_t payload_end = bytes.size() - 4U;
    for (std::uint32_t i = 0U; i < count; ++i) {
        ManifestTableMeta table;
        if (!coding::DecodeFixed64(bytes, offset, &table.file_number)) {
            return Status::Corruption("Failed to decode Manifest V2 file_number");
        }
        offset += 8U;
        if (!coding::DecodeFixed32(bytes, offset, &table.level)) {
            return Status::Corruption("Failed to decode Manifest V2 level");
        }
        offset += 4U;
        if (!coding::DecodeFixed64(bytes, offset, &table.file_size)) {
            return Status::Corruption("Failed to decode Manifest V2 file_size");
        }
        offset += 8U;
        if (!coding::DecodeFixed64(bytes, offset, &table.smallest_sequence)) {
            return Status::Corruption("Failed to decode Manifest V2 smallest_sequence");
        }
        offset += 8U;
        if (!coding::DecodeFixed64(bytes, offset, &table.largest_sequence)) {
            return Status::Corruption("Failed to decode Manifest V2 largest_sequence");
        }
        offset += 8U;
        std::string_view smallest;
        if (!coding::ReadLengthPrefixed(bytes, &offset, &smallest).ok()) {
            return Status::Corruption("Failed to decode Manifest V2 smallest_key");
        }
        std::string_view largest;
        if (!coding::ReadLengthPrefixed(bytes, &offset, &largest).ok()) {
            return Status::Corruption("Failed to decode Manifest V2 largest_key");
        }
        table.smallest_key.assign(smallest);
        table.largest_key.assign(largest);
        if (table.file_number == 0U || table.level > 32U ||
            !seen.insert(table.file_number).second ||
            (!table.smallest_key.empty() && !table.largest_key.empty() &&
             table.smallest_key > table.largest_key) ||
            offset > payload_end) {
            return Status::Corruption("Invalid Manifest V2 table metadata");
        }
        decoded.tables.push_back(std::move(table));
    }
    if (offset != payload_end) {
        return Status::Corruption("Manifest V2 contains trailing bytes");
    }
    *state = std::move(decoded);
    return Status::Ok();
}

Status Decode(std::string_view bytes, ManifestState* state) {
    std::uint32_t magic = 0U;
    std::uint32_t version = 0U;
    if (!coding::DecodeFixed32(bytes, 0U, &magic) ||
        !coding::DecodeFixed32(bytes, 4U, &version) || magic != kMagic) {
        return Status::Corruption("Invalid Manifest magic/version header");
    }
    if (version == kVersion1) {
        return DecodeV1(bytes, state);
    }
    if (version == kVersion2) {
        return DecodeV2(bytes, state);
    }
    return Status::Corruption("Unsupported Manifest format version");
}

}  // namespace

std::string Manifest::CurrentPath(const std::string& directory) {
    return (fs::path(directory) / "CURRENT").string();
}

std::string Manifest::ManifestPath(const std::string& directory) {
    return (fs::path(directory) / kManifestName).string();
}

Status Manifest::Save(const std::string& directory, const ManifestState& state) {
    if (state.next_file_number == 0U ||
        state.tables.size() > std::numeric_limits<std::uint32_t>::max()) {
        return Status::InvalidArgument("Invalid ManifestState");
    }
    std::set<std::uint64_t> seen;
    for (const auto& table : state.tables) {
        if (table.file_number == 0U || table.level > 32U ||
            !seen.insert(table.file_number).second ||
            (!table.smallest_key.empty() && !table.largest_key.empty() &&
             table.smallest_key > table.largest_key)) {
            return Status::InvalidArgument("Invalid Manifest table metadata");
        }
    }
    Status status = AtomicWrite(ManifestPath(directory), EncodeV2(state));
    if (!status.ok()) {
        return status;
    }
    const std::string current = std::string(kManifestName) + "\n";
    return AtomicWrite(CurrentPath(directory), current);
}

Status Manifest::LoadOrCreate(const std::string& directory,
                              ManifestState* state) {
    if (state == nullptr) {
        return Status::InvalidArgument("Manifest state output must not be null");
    }
    const fs::path current = CurrentPath(directory);
    std::error_code ec;
    if (!fs::exists(current, ec)) {
        if (ec) {
            return Status::IOError("Failed to inspect CURRENT: " + ec.message());
        }
        ManifestState empty;
        Status status = Save(directory, empty);
        if (!status.ok()) {
            return status;
        }
        *state = std::move(empty);
        return Status::Ok();
    }

    std::string current_text;
    Status status = ReadWholeFile(current, &current_text);
    if (!status.ok()) {
        return status;
    }
    while (!current_text.empty() &&
           (current_text.back() == '\n' || current_text.back() == '\r')) {
        current_text.pop_back();
    }
    if (current_text != kManifestName) {
        return Status::Corruption("CURRENT points to unknown Manifest: " + current_text);
    }
    std::string bytes;
    status = ReadWholeFile(fs::path(directory) / current_text, &bytes);
    if (!status.ok()) {
        return status;
    }
    return Decode(bytes, state);
}

}  // namespace minikv
