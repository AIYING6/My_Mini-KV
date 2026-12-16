#include "minikv/wal.h"

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <limits>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>

#include "minikv/coding.h"
#include "minikv/crc32c.h"
#include "minikv/file_io.h"

namespace minikv {
namespace {

constexpr std::uint32_t kMagic = 0x314B564DU;  // "MVK1" little-endian bytes.
constexpr std::uint16_t kFormatVersion = 1U;
constexpr std::uint16_t kRecordTypeWriteBatch = 1U;
constexpr std::size_t kHeaderBytes = 24U;
constexpr std::uint32_t kMaxPayloadBytes = 64U * 1024U * 1024U;

Status ErrnoStatus(std::string_view operation, const std::string& path,
                   int error) {
    if (error == ENOSPC) {
        return Status::NoSpace(std::string(operation) + " " + path + ": " +
                               std::strerror(error));
    }
    return Status::IOError(std::string(operation) + " " + path + ": " +
                           std::strerror(error));
}

Status ReadUpTo(int fd, void* buffer, std::size_t bytes, std::size_t* bytes_read,
                const std::string& path) {
    if (bytes_read == nullptr) {
        return Status::InvalidArgument("bytes_read must not be null");
    }
    auto* out = static_cast<unsigned char*>(buffer);
    std::size_t total = 0U;
    while (total < bytes) {
        const ssize_t n = ::read(fd, out + total, bytes - total);
        if (n > 0) {
            total += static_cast<std::size_t>(n);
            continue;
        }
        if (n == 0) {
            *bytes_read = total;
            return Status::Ok();
        }
        if (errno == EINTR) {
            continue;
        }
        return ErrnoStatus("read", path, errno);
    }
    *bytes_read = total;
    return Status::Ok();
}

std::string EncodeBatchPayload(const WriteBatch& batch) {
    std::string payload;
    coding::PutFixed32(&payload, static_cast<std::uint32_t>(batch.size()));
    for (const auto& operation : batch.operations()) {
        payload.push_back(static_cast<char>(operation.type));
        coding::PutLengthPrefixed(&payload, operation.key);
        coding::PutLengthPrefixed(&payload, operation.value);
    }
    return payload;
}

Status DecodeBatchPayload(std::string_view payload, WriteBatch* batch) {
    if (batch == nullptr) {
        return Status::InvalidArgument("batch must not be null");
    }
    std::uint32_t count = 0U;
    if (!coding::DecodeFixed32(payload, 0U, &count)) {
        return Status::Corruption("WAL batch is missing operation count");
    }
    std::size_t offset = 4U;
    for (std::uint32_t index = 0U; index < count; ++index) {
        if (offset >= payload.size()) {
            return Status::Corruption("WAL operation is truncated");
        }
        const auto type = static_cast<ValueType>(
            static_cast<unsigned char>(payload[offset++]));
        std::string_view key;
        std::string_view value;
        Status status = coding::ReadLengthPrefixed(payload, &offset, &key);
        if (!status.ok()) {
            return status;
        }
        status = coding::ReadLengthPrefixed(payload, &offset, &value);
        if (!status.ok()) {
            return status;
        }

        if (type == ValueType::kPut) {
            status = batch->Put(std::string(key), std::string(value));
        } else if (type == ValueType::kDelete) {
            if (!value.empty()) {
                return Status::Corruption("DELETE operation unexpectedly has a value");
            }
            status = batch->Delete(std::string(key));
        } else {
            return Status::Corruption("unknown WAL operation type");
        }
        if (!status.ok()) {
            return Status::Corruption("WAL contains an invalid key");
        }
    }
    if (offset != payload.size()) {
        return Status::Corruption("WAL batch has trailing bytes");
    }
    return Status::Ok();
}

}  // namespace

WalWriter::~WalWriter() {
    (void)Close();
}

Status WalWriter::Open(const std::string& path) {
    if (is_open()) {
        return Status::Busy("WAL is already open");
    }
    const int fd = ::open(path.c_str(), O_CREAT | O_WRONLY | O_APPEND | O_CLOEXEC,
                          0644);
    if (fd < 0) {
        return ErrnoStatus("open", path, errno);
    }
    fd_ = fd;
    path_ = path;
    // Seed the in-memory size counter from the file so re-opening an existing
    // segment (e.g. after a restart) reports the right size. This fstat is
    // off the hot path; Append() itself never stats.
    struct stat st {};
    bytes_written_ = (::fstat(fd, &st) == 0) ? static_cast<std::uint64_t>(st.st_size) : 0U;
    return Status::Ok();
}

Status WalWriter::Append(std::uint64_t first_sequence, const WriteBatch& batch,
                         SyncMode sync_mode) {
    if (!is_open()) {
        return Status::Shutdown("WAL is not open");
    }
    if (batch.empty()) {
        return Status::InvalidArgument("cannot append an empty WriteBatch");
    }
    if (first_sequence == 0U) {
        return Status::InvalidArgument("sequence numbers start at 1");
    }
    if (batch.size() > std::numeric_limits<std::uint32_t>::max()) {
        return Status::InvalidArgument("WriteBatch has too many operations");
    }

    const std::string payload = EncodeBatchPayload(batch);
    if (payload.size() > kMaxPayloadBytes) {
        return Status::InvalidArgument("WAL payload exceeds 64 MiB limit");
    }

    std::string checksum_input;
    coding::PutFixed16(&checksum_input, kFormatVersion);
    coding::PutFixed16(&checksum_input, kRecordTypeWriteBatch);
    coding::PutFixed32(&checksum_input, static_cast<std::uint32_t>(payload.size()));
    coding::PutFixed64(&checksum_input, first_sequence);
    checksum_input.append(payload);
    const std::uint32_t checksum = Crc32c(checksum_input);

    std::string record;
    record.reserve(kHeaderBytes + payload.size());
    coding::PutFixed32(&record, kMagic);
    coding::PutFixed16(&record, kFormatVersion);
    coding::PutFixed16(&record, kRecordTypeWriteBatch);
    coding::PutFixed32(&record, static_cast<std::uint32_t>(payload.size()));
    coding::PutFixed64(&record, first_sequence);
    coding::PutFixed32(&record, checksum);
    record.append(payload);

    Status status = WriteAll(fd_, record, path_);
    if (!status.ok()) {
        return status;
    }
    bytes_written_ += record.size();
    if (sync_mode == SyncMode::kAlways) {
        return Sync();
    }
    return Status::Ok();
}

Status WalWriter::Sync() {
    if (!is_open()) {
        return Status::Shutdown("WAL is not open");
    }
    while (::fdatasync(fd_) != 0) {
        if (errno == EINTR) {
            continue;
        }
        return ErrnoStatus("fdatasync", path_, errno);
    }
    return Status::Ok();
}

Status WalWriter::Reset() {
    if (!is_open()) {
        return Status::Shutdown("WAL is not open");
    }
    while (::ftruncate(fd_, 0) != 0) {
        if (errno == EINTR) {
            continue;
        }
        return ErrnoStatus("ftruncate", path_, errno);
    }
    bytes_written_ = 0U;
    return Sync();
}

Status WalWriter::Close() {
    if (!is_open()) {
        return Status::Ok();
    }
    const int fd = fd_;
    const std::string path = path_;
    fd_ = -1;
    path_.clear();
    bytes_written_ = 0U;
    if (::close(fd) != 0 && errno != EINTR) {
        return ErrnoStatus("close", path, errno);
    }
    return Status::Ok();
}

Status ReplayWal(const std::string& path, const WalRecordCallback& callback,
                 std::uint64_t* max_sequence, WalReplayInfo* replay_info) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        if (errno == ENOENT) {
            if (max_sequence != nullptr) {
                *max_sequence = 0U;
            }
            if (replay_info != nullptr) {
                *replay_info = {};
            }
            return Status::Ok();
        }
        return ErrnoStatus("open", path, errno);
    }

    Status result = Status::Ok();
    std::uint64_t local_max = 0U;
    WalReplayInfo local_info;
    for (;;) {
        unsigned char header[kHeaderBytes]{};
        std::size_t header_read = 0U;
        result = ReadUpTo(fd, header, sizeof(header), &header_read, path);
        if (!result.ok()) {
            break;
        }
        if (header_read == 0U) {
            break;
        }
        if (header_read < sizeof(header)) {
            local_info.truncated_tail = true;
            break;  // crash-truncated final header
        }

        const std::string_view header_view(
            reinterpret_cast<const char*>(header), sizeof(header));
        std::uint32_t magic = 0U;
        std::uint16_t version = 0U;
        std::uint16_t type = 0U;
        std::uint32_t payload_length = 0U;
        std::uint64_t first_sequence = 0U;
        std::uint32_t expected_checksum = 0U;
        if (!coding::DecodeFixed32(header_view, 0U, &magic) ||
            !coding::DecodeFixed16(header_view, 4U, &version) ||
            !coding::DecodeFixed16(header_view, 6U, &type) ||
            !coding::DecodeFixed32(header_view, 8U, &payload_length) ||
            !coding::DecodeFixed64(header_view, 12U, &first_sequence) ||
            !coding::DecodeFixed32(header_view, 20U, &expected_checksum)) {
            result = Status::Corruption("failed to decode WAL header");
            break;
        }
        if (magic != kMagic || version != kFormatVersion ||
            type != kRecordTypeWriteBatch) {
            result = Status::Corruption("invalid WAL magic/version/type");
            break;
        }
        if (payload_length > kMaxPayloadBytes) {
            result = Status::Corruption("WAL payload length exceeds safety limit");
            break;
        }

        std::string payload(payload_length, '\0');
        std::size_t payload_read = 0U;
        result = ReadUpTo(fd, payload.data(), payload.size(), &payload_read, path);
        if (!result.ok()) {
            break;
        }
        if (payload_read < payload.size()) {
            local_info.truncated_tail = true;
            result = Status::Ok();
            break;  // crash-truncated final payload
        }

        std::string checksum_input;
        coding::PutFixed16(&checksum_input, version);
        coding::PutFixed16(&checksum_input, type);
        coding::PutFixed32(&checksum_input, payload_length);
        coding::PutFixed64(&checksum_input, first_sequence);
        checksum_input.append(payload);
        if (Crc32c(checksum_input) != expected_checksum) {
            result = Status::Corruption("WAL checksum mismatch");
            break;
        }

        WalRecord record;
        record.first_sequence = first_sequence;
        result = DecodeBatchPayload(payload, &record.batch);
        if (!result.ok()) {
            break;
        }
        if (record.batch.empty()) {
            result = Status::Corruption("WAL contains an empty WriteBatch");
            break;
        }

        const std::uint64_t operation_count =
            static_cast<std::uint64_t>(record.batch.size());
        if (first_sequence == 0U ||
            first_sequence > std::numeric_limits<std::uint64_t>::max() -
                                 operation_count + 1U) {
            result = Status::Corruption("WAL sequence range is invalid");
            break;
        }
        const std::uint64_t record_max = first_sequence + operation_count - 1U;
        if (first_sequence <= local_max) {
            result = Status::Corruption("WAL sequence is not strictly increasing");
            break;
        }
        local_max = record_max;

        result = callback(record);
        if (!result.ok()) {
            break;
        }
        local_info.valid_bytes += sizeof(header) + payload.size();
    }

    const int close_error = ::close(fd);
    if (result.ok() && close_error != 0 && errno != EINTR) {
        result = ErrnoStatus("close", path, errno);
    }
    if (result.ok() && max_sequence != nullptr) {
        *max_sequence = local_max;
    }
    if (result.ok() && replay_info != nullptr) {
        *replay_info = local_info;
    }
    return result;
}

}  // namespace minikv
