#include "minikv/sstable.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <limits>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>
#include <zstd.h>

#include "minikv/bloom_filter.h"
#include "minikv/coding.h"
#include "minikv/crc32c.h"
#include "minikv/file_io.h"

namespace minikv {
namespace {
namespace fs = std::filesystem;

constexpr std::uint32_t kHeaderMagic = 0x31545353U;  // "SST1"
constexpr std::uint32_t kFooterMagic = 0x31525446U;  // "FTR1"
constexpr std::uint32_t kFormatVersionV1 = 1U;
constexpr std::uint32_t kFormatVersionV2 = 2U;
constexpr std::uint32_t kFormatVersion = 3U;
constexpr std::size_t kHeaderBytes = 20U;
constexpr std::size_t kFooterBytes = 48U;
constexpr std::size_t kBlockTrailerBytes = 4U;
constexpr std::uint32_t kMaxBlockBytes = 64U * 1024U * 1024U;
constexpr std::uint64_t kMaxIndexBytes = 64ULL * 1024ULL * 1024ULL;

Status ErrnoStatus(std::string_view operation, const std::string& path) {
    const int error = errno;
    if (error == ENOSPC) {
        return Status::NoSpace(std::string(operation) + " " + path + ": " +
                               std::strerror(error));
    }
    return Status::IOError(std::string(operation) + " " + path + ": " +
                           std::strerror(error));
}

Status CloseFd(int fd, const std::string& path, Status status) {
    if (::close(fd) != 0 && status.ok() && errno != EINTR) {
        return ErrnoStatus("close", path);
    }
    return status;
}

std::size_t SharedPrefix(std::string_view left, std::string_view right) {
    const std::size_t limit = std::min(left.size(), right.size());
    std::size_t shared = 0U;
    while (shared < limit && left[shared] == right[shared]) {
        ++shared;
    }
    return shared;
}

bool IsInternalSorted(const std::vector<std::pair<std::string, MemEntry>>& entries) {
    for (std::size_t index = 1U; index < entries.size(); ++index) {
        const auto& previous = entries[index - 1U];
        const auto& current = entries[index];
        if (previous.first > current.first) {
            return false;
        }
        if (previous.first == current.first &&
            previous.second.sequence <= current.second.sequence) {
            return false;
        }
    }
    return true;
}

}  // namespace

Status ValidateSSTableOptions(const SSTableOptions& options) {
    if (options.block_size < 256U || options.block_size > kMaxBlockBytes ||
        options.restart_interval == 0U ||
        options.restart_interval > std::numeric_limits<std::uint32_t>::max() ||
        (options.compression != CompressionType::kNone &&
         options.compression != CompressionType::kZstd) ||
        (options.compression == CompressionType::kZstd &&
         (options.zstd_level < 1 || options.zstd_level > ZSTD_maxCLevel()))) {
        return Status::InvalidArgument(
            "invalid SSTable block/restart/compression options");
    }
    return Status::Ok();
}

DataBlockBuilder::DataBlockBuilder(std::size_t restart_interval)
    : restart_interval_(restart_interval == 0U ? 1U : restart_interval) {}

Status DataBlockBuilder::Add(std::string_view key, const MemEntry& entry) {
    if (key.empty()) {
        return Status::InvalidArgument("SSTable key must not be empty");
    }
    if (!last_key_.empty() &&
        (key < last_key_ || (key == last_key_ && entry.sequence >= last_sequence_))) {
        return Status::InvalidArgument(
            "DataBlock records must be ordered by user key ASC, sequence DESC");
    }
    if (payload_.size() > std::numeric_limits<std::uint32_t>::max()) {
        return Status::InvalidArgument("DataBlock exceeds 4 GiB offset range");
    }

    std::size_t shared = 0U;
    if (entries_since_restart_ >= restart_interval_ || restart_offsets_.empty()) {
        restart_offsets_.push_back(static_cast<std::uint32_t>(payload_.size()));
        entries_since_restart_ = 0U;
    } else {
        shared = SharedPrefix(last_key_, key);
    }

    const std::string_view suffix = key.substr(shared);
    if (shared > std::numeric_limits<std::uint32_t>::max() ||
        suffix.size() > std::numeric_limits<std::uint32_t>::max() ||
        entry.value.size() > std::numeric_limits<std::uint32_t>::max()) {
        return Status::InvalidArgument("key/value exceeds SSTable field limit");
    }

    coding::PutFixed32(&payload_, static_cast<std::uint32_t>(shared));
    coding::PutFixed32(&payload_, static_cast<std::uint32_t>(suffix.size()));
    coding::PutFixed32(&payload_, static_cast<std::uint32_t>(entry.value.size()));
    coding::PutFixed64(&payload_, entry.sequence);
    payload_.push_back(static_cast<char>(entry.tombstone ? 1U : 0U));
    payload_.append(suffix);
    payload_.append(entry.value);

    last_key_.assign(key);
    last_sequence_ = entry.sequence;
    ++entries_since_restart_;
    ++entry_count_;
    return Status::Ok();
}

std::string DataBlockBuilder::Finish() const {
    std::string result = payload_;
    for (const std::uint32_t offset : restart_offsets_) {
        coding::PutFixed32(&result, offset);
    }
    coding::PutFixed32(&result, static_cast<std::uint32_t>(restart_offsets_.size()));
    return result;
}

std::size_t DataBlockBuilder::EstimatedSize() const noexcept {
    return payload_.size() + restart_offsets_.size() * 4U + 4U;
}

Status DecodeDataBlock(
    std::string_view payload,
    std::vector<std::pair<std::string, MemEntry>>* entries,
    std::vector<std::uint32_t>* restart_offsets) {
    if (entries == nullptr) {
        return Status::InvalidArgument("entries output must not be null");
    }
    entries->clear();
    if (payload.size() < 4U) {
        return Status::Corruption("DataBlock is too small");
    }

    std::uint32_t restart_count = 0U;
    if (!coding::DecodeFixed32(payload, payload.size() - 4U, &restart_count)) {
        return Status::Corruption("DataBlock restart count is truncated");
    }
    const std::uint64_t restart_bytes = static_cast<std::uint64_t>(restart_count) * 4ULL;
    if (restart_bytes + 4ULL > payload.size()) {
        return Status::Corruption("DataBlock restart array exceeds payload");
    }
    const std::size_t restart_start =
        payload.size() - 4U - static_cast<std::size_t>(restart_bytes);
    if (restart_count == 0U && restart_start != 0U) {
        return Status::Corruption("non-empty DataBlock has no restart point");
    }

    std::vector<std::uint32_t> restarts;
    restarts.reserve(restart_count);
    for (std::uint32_t index = 0U; index < restart_count; ++index) {
        std::uint32_t offset = 0U;
        if (!coding::DecodeFixed32(payload, restart_start + index * 4U, &offset) ||
            offset >= restart_start ||
            (!restarts.empty() && offset <= restarts.back())) {
            return Status::Corruption("DataBlock restart offset is invalid");
        }
        restarts.push_back(offset);
    }
    if (!restarts.empty() && restarts.front() != 0U) {
        return Status::Corruption("first DataBlock restart must be offset zero");
    }

    std::size_t offset = 0U;
    std::string previous_key;
    std::uint64_t previous_sequence = 0U;
    std::size_t restart_index = 0U;
    while (offset < restart_start) {
        const std::size_t entry_offset = offset;
        std::uint32_t shared = 0U;
        std::uint32_t suffix_length = 0U;
        std::uint32_t value_length = 0U;
        std::uint64_t sequence = 0U;
        if (!coding::DecodeFixed32(payload, offset, &shared) ||
            !coding::DecodeFixed32(payload, offset + 4U, &suffix_length) ||
            !coding::DecodeFixed32(payload, offset + 8U, &value_length) ||
            !coding::DecodeFixed64(payload, offset + 12U, &sequence)) {
            return Status::Corruption("DataBlock entry header is truncated");
        }
        offset += 20U;
        if (offset >= restart_start) {
            return Status::Corruption("DataBlock entry type is truncated");
        }
        const unsigned char type = static_cast<unsigned char>(payload[offset++]);
        if (type > 1U || shared > previous_key.size()) {
            return Status::Corruption("DataBlock shared prefix/type is invalid");
        }
        const std::uint64_t bytes_needed =
            static_cast<std::uint64_t>(suffix_length) + value_length;
        if (bytes_needed > restart_start - offset) {
            return Status::Corruption("DataBlock key/value is truncated");
        }

        const bool is_restart =
            restart_index < restarts.size() && restarts[restart_index] == entry_offset;
        if (is_restart) {
            if (shared != 0U) {
                return Status::Corruption("restart entry must store full key");
            }
            ++restart_index;
        }

        std::string key = previous_key.substr(0U, shared);
        key.append(payload.substr(offset, suffix_length));
        offset += suffix_length;
        std::string value(payload.substr(offset, value_length));
        offset += value_length;
        if (key.empty() ||
            (!entries->empty() &&
             (entries->back().first > key ||
              (entries->back().first == key && previous_sequence <= sequence)))) {
            return Status::Corruption(
                "DataBlock records violate user key ASC, sequence DESC order");
        }
        entries->emplace_back(
            std::move(key), MemEntry{sequence, type == 1U, std::move(value)});
        previous_key = entries->back().first;
        previous_sequence = sequence;
    }
    if (offset != restart_start || restart_index != restarts.size()) {
        return Status::Corruption("DataBlock restart/entry boundaries are inconsistent");
    }
    if (restart_offsets != nullptr) {
        *restart_offsets = std::move(restarts);
    }
    return Status::Ok();
}

SSTableReader::SSTableReader(int fd, SSTableMeta meta,
                             std::vector<IndexEntry> index,
                             std::string bloom_filter,
                             std::shared_ptr<BlockCache> block_cache)
    : fd_(fd),
      meta_(std::move(meta)),
      index_(std::move(index)),
      bloom_filter_(std::move(bloom_filter)),
      block_cache_(std::move(block_cache)) {}

SSTableReader::~SSTableReader() {
    if (fd_ >= 0) {
        (void)::close(fd_);
    }
}

Status SSTableReader::Open(const std::string& path, std::uint64_t file_number,
                           std::shared_ptr<SSTableReader>* reader,
                           std::shared_ptr<BlockCache> block_cache) {
    if (reader == nullptr) {
        return Status::InvalidArgument("reader output must not be null");
    }
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return ErrnoStatus("open", path);
    }
    struct stat st {};
    if (::fstat(fd, &st) != 0) {
        return CloseFd(fd, path, ErrnoStatus("fstat", path));
    }
    if (st.st_size < static_cast<off_t>(kHeaderBytes + kFooterBytes)) {
        return CloseFd(fd, path, Status::Corruption("SSTable file is too small"));
    }

    unsigned char header[kHeaderBytes]{};
    Status status = PreadAll(fd, 0U, header, sizeof(header), path);
    if (!status.ok()) {
        return CloseFd(fd, path, status);
    }
    const std::string_view header_view(reinterpret_cast<const char*>(header),
                                       sizeof(header));
    std::uint32_t magic = 0U;
    std::uint32_t version = 0U;
    std::uint32_t block_size = 0U;
    std::uint32_t restart_interval = 0U;
    std::uint32_t header_crc = 0U;
    if (!coding::DecodeFixed32(header_view, 0U, &magic) ||
        !coding::DecodeFixed32(header_view, 4U, &version) ||
        !coding::DecodeFixed32(header_view, 8U, &block_size) ||
        !coding::DecodeFixed32(header_view, 12U, &restart_interval) ||
        !coding::DecodeFixed32(header_view, 16U, &header_crc)) {
        return CloseFd(fd, path, Status::Corruption("SSTable header decode failed"));
    }
    if (magic != kHeaderMagic ||
        (version != kFormatVersionV1 && version != kFormatVersionV2 &&
         version != kFormatVersion) ||
        block_size < 256U ||
        block_size > kMaxBlockBytes || restart_interval == 0U) {
        return CloseFd(fd, path, Status::Corruption("SSTable header is invalid"));
    }
    if (Crc32c(header_view.substr(0U, 16U)) != header_crc) {
        return CloseFd(fd, path, Status::Corruption("SSTable header checksum mismatch"));
    }

    const std::uint64_t footer_offset =
        static_cast<std::uint64_t>(st.st_size) - kFooterBytes;
    unsigned char footer[kFooterBytes]{};
    status = PreadAll(fd, footer_offset, footer, sizeof(footer), path);
    if (!status.ok()) {
        return CloseFd(fd, path, status);
    }
    const std::string_view footer_view(reinterpret_cast<const char*>(footer),
                                       sizeof(footer));
    std::uint64_t index_offset = 0U;
    std::uint64_t index_size = 0U;
    std::uint64_t entry_count = 0U;
    std::uint64_t smallest_sequence = 0U;
    std::uint64_t largest_sequence = 0U;
    std::uint32_t footer_magic = 0U;
    std::uint32_t footer_version = 0U;
    if (!coding::DecodeFixed64(footer_view, 0U, &index_offset) ||
        !coding::DecodeFixed64(footer_view, 8U, &index_size) ||
        !coding::DecodeFixed64(footer_view, 16U, &entry_count) ||
        !coding::DecodeFixed64(footer_view, 24U, &smallest_sequence) ||
        !coding::DecodeFixed64(footer_view, 32U, &largest_sequence) ||
        !coding::DecodeFixed32(footer_view, 40U, &footer_magic) ||
        !coding::DecodeFixed32(footer_view, 44U, &footer_version)) {
        return CloseFd(fd, path, Status::Corruption("SSTable footer decode failed"));
    }
    if (footer_magic != kFooterMagic || footer_version != version ||
        (footer_version != kFormatVersionV1 && footer_version != kFormatVersionV2 &&
         footer_version != kFormatVersion) ||
        index_size > kMaxIndexBytes || index_offset < kHeaderBytes ||
        index_offset + index_size + kBlockTrailerBytes != footer_offset) {
        return CloseFd(fd, path, Status::Corruption("SSTable footer/index range is invalid"));
    }

    std::string index_payload(static_cast<std::size_t>(index_size), '\0');
    status = PreadAll(fd, index_offset, index_payload.data(), index_payload.size(), path);
    if (!status.ok()) {
        return CloseFd(fd, path, status);
    }
    unsigned char crc_bytes[4]{};
    status = PreadAll(fd, index_offset + index_size, crc_bytes, sizeof(crc_bytes), path);
    if (!status.ok()) {
        return CloseFd(fd, path, status);
    }
    std::uint32_t expected_crc = 0U;
    const std::string_view crc_view(reinterpret_cast<const char*>(crc_bytes),
                                    sizeof(crc_bytes));
    if (!coding::DecodeFixed32(crc_view, 0U, &expected_crc) ||
        Crc32c(index_payload) != expected_crc) {
        return CloseFd(fd, path, Status::Corruption("SSTable index checksum mismatch"));
    }

    std::vector<IndexEntry> index;
    std::size_t offset = 0U;
    std::string previous_last_key;
    while (offset < index_payload.size()) {
        std::string_view last_key;
        status = coding::ReadLengthPrefixed(index_payload, &offset, &last_key);
        if (!status.ok()) {
            return CloseFd(fd, path, Status::Corruption("SSTable index key is damaged"));
        }
        std::uint64_t block_offset = 0U;
        std::uint32_t payload_size = 0U;
        if (!coding::DecodeFixed64(index_payload, offset, &block_offset) ||
            !coding::DecodeFixed32(index_payload, offset + 8U, &payload_size)) {
            return CloseFd(fd, path, Status::Corruption("SSTable index entry is truncated"));
        }
        offset += 12U;

        std::uint32_t uncompressed_size = payload_size;
        CompressionType compression = CompressionType::kNone;
        if (version >= kFormatVersion) {
            std::uint32_t compression_value = 0U;
            if (!coding::DecodeFixed32(index_payload, offset, &uncompressed_size) ||
                !coding::DecodeFixed32(index_payload, offset + 4U,
                                       &compression_value)) {
                return CloseFd(
                    fd, path,
                    Status::Corruption("SSTable compressed index entry is truncated"));
            }
            offset += 8U;
            if (compression_value >
                static_cast<std::uint32_t>(CompressionType::kZstd)) {
                return CloseFd(fd, path,
                               Status::Corruption("SSTable compression type is invalid"));
            }
            compression = static_cast<CompressionType>(compression_value);
        }
        if (last_key.empty() ||
            (!previous_last_key.empty() && last_key <= previous_last_key) ||
            payload_size == 0U || payload_size > kMaxBlockBytes ||
            uncompressed_size == 0U || uncompressed_size > kMaxBlockBytes ||
            (compression == CompressionType::kNone &&
             payload_size != uncompressed_size) ||
            block_offset < kHeaderBytes ||
            block_offset + payload_size + kBlockTrailerBytes > index_offset) {
            return CloseFd(fd, path, Status::Corruption("SSTable index entry is invalid"));
        }
        index.push_back(IndexEntry{std::string(last_key), block_offset, payload_size,
                                   uncompressed_size, compression});
        previous_last_key.assign(last_key);
    }
    if (index.empty() != (entry_count == 0U)) {
        return CloseFd(fd, path, Status::Corruption("SSTable index/entry count mismatch"));
    }

    SSTableMeta meta;
    meta.file_number = file_number;
    meta.path = path;
    meta.file_size = static_cast<std::uint64_t>(st.st_size);
    meta.entry_count = entry_count;
    meta.smallest_sequence = smallest_sequence;
    meta.largest_sequence = largest_sequence;
    meta.data_block_count = index.size();
    if (!index.empty()) {
        meta.largest_key = index.back().last_key;
    }

    std::string bloom_filter;
    status = ReadBloomFile(path + ".bloom", &bloom_filter);
    if (!status.ok()) {
        return CloseFd(fd, path, status);
    }

    auto temp = std::shared_ptr<SSTableReader>(
        new SSTableReader(fd, meta, std::move(index),
                          std::move(bloom_filter), std::move(block_cache)));
    if (!temp->index_.empty()) {
        std::vector<std::pair<std::string, MemEntry>> first_block;
        status = temp->ReadBlock(temp->index_.front(), &first_block);
        if (!status.ok() || first_block.empty()) {
            temp->fd_ = -1;
            return CloseFd(fd, path,
                           status.ok() ? Status::Corruption("first data block is empty")
                                       : status);
        }
        temp->meta_.smallest_key = first_block.front().first;
    }
    *reader = std::move(temp);
    return Status::Ok();
}

Status SSTableReader::LoadBlockPayload(
    const IndexEntry& index_entry,
    std::string* payload) const {
    if (payload == nullptr) {
        return Status::InvalidArgument("payload output must not be null");
    }
    const BlockCacheKey cache_key{meta_.file_number, index_entry.offset};
    if (block_cache_ != nullptr && block_cache_->Get(cache_key, payload)) {
        return Status::Ok();
    }

    std::string stored_payload(index_entry.payload_size, '\0');
    Status status = PreadAll(fd_, index_entry.offset, stored_payload.data(),
                             stored_payload.size(), meta_.path);
    if (!status.ok()) {
        return status;
    }
    unsigned char crc_bytes[4]{};
    status = PreadAll(fd_, index_entry.offset + index_entry.payload_size, crc_bytes,
                      sizeof(crc_bytes), meta_.path);
    if (!status.ok()) {
        return status;
    }
    std::uint32_t expected_crc = 0U;
    const std::string_view crc_view(reinterpret_cast<const char*>(crc_bytes),
                                    sizeof(crc_bytes));
    if (!coding::DecodeFixed32(crc_view, 0U, &expected_crc) ||
        Crc32c(stored_payload) != expected_crc) {
        return Status::Corruption("SSTable data block checksum mismatch");
    }

    switch (index_entry.compression) {
        case CompressionType::kNone:
            *payload = std::move(stored_payload);
            break;
        case CompressionType::kZstd: {
            payload->resize(index_entry.uncompressed_size);
            const std::size_t decoded =
                ZSTD_decompress(payload->data(), payload->size(), stored_payload.data(),
                                stored_payload.size());
            if (ZSTD_isError(decoded) != 0U || decoded != payload->size()) {
                return Status::Corruption("SSTable Zstd block decompression failed");
            }
            break;
        }
    }

    if (block_cache_ != nullptr) {
        block_cache_->Put(cache_key, *payload);
    }
    return Status::Ok();
}

Status SSTableReader::ReadBlock(
    const IndexEntry& index_entry,
    std::vector<std::pair<std::string, MemEntry>>* entries) const {
    std::string payload;
    Status status = LoadBlockPayload(index_entry, &payload);
    if (!status.ok()) {
        return status;
    }
    return DecodeDataBlock(payload, entries);
}

namespace {

// Decodes one prefix-compressed entry at `offset` inside `payload` whose
// restart region ends at `restart_start`. Returns false on any structural
// error, which callers treat the same way DecodeDataBlock would.
bool DecodeEntryAt(std::string_view payload, std::size_t restart_start,
                   std::size_t* offset, std::string_view previous_key,
                   std::string* key, MemEntry* entry) {
    std::uint32_t shared = 0U;
    std::uint32_t suffix_length = 0U;
    std::uint32_t value_length = 0U;
    std::uint64_t sequence = 0U;
    if (*offset + 20U > restart_start ||
        !coding::DecodeFixed32(payload, *offset, &shared) ||
        !coding::DecodeFixed32(payload, *offset + 4U, &suffix_length) ||
        !coding::DecodeFixed32(payload, *offset + 8U, &value_length) ||
        !coding::DecodeFixed64(payload, *offset + 12U, &sequence)) {
        return false;
    }
    *offset += 20U;
    if (*offset >= restart_start) {
        return false;
    }
    const unsigned char type = static_cast<unsigned char>(payload[*offset]);
    ++*offset;
    if (type > 1U || shared > previous_key.size()) {
        return false;
    }
    const std::uint64_t bytes_needed =
        static_cast<std::uint64_t>(suffix_length) + value_length;
    if (bytes_needed > restart_start - *offset) {
        return false;
    }
    key->assign(previous_key.substr(0U, shared));
    key->append(payload.substr(*offset, suffix_length));
    *offset += suffix_length;
    entry->sequence = sequence;
    entry->tombstone = type == 1U;
    entry->value.assign(payload.substr(*offset, value_length));
    *offset += value_length;
    return !key->empty();
}

}  // namespace

GetResult SSTableReader::GetInBlock(const std::string& payload, std::string_view key,
                                    std::uint64_t snapshot_sequence,
                                    Status* status) const {
    // Slow path: fully validated decode. Shared by the fallback below so the
    // fast path never changes error or result semantics.
    const auto slow_lookup = [&]() -> GetResult {
        std::vector<std::pair<std::string, MemEntry>> entries;
        *status = DecodeDataBlock(payload, &entries);
        if (!status->ok()) {
            return {};
        }
        const auto first = std::lower_bound(
            entries.begin(), entries.end(), key,
            [](const auto& entry, std::string_view target) { return entry.first < target; });
        for (auto found = first; found != entries.end() && found->first == key; ++found) {
            if (found->second.sequence <= snapshot_sequence) {
                return GetResult{true, found->second.tombstone, found->second.sequence,
                                 found->second.value};
            }
        }
        return {};
    };

    // The fast path needs the restart array trailer. Anything structurally off
    // falls back to the validated decode.
    if (payload.size() < 4U) {
        return slow_lookup();
    }
    std::uint32_t restart_count = 0U;
    if (!coding::DecodeFixed32(payload, payload.size() - 4U, &restart_count) ||
        restart_count == 0U) {
        return slow_lookup();
    }
    const std::uint64_t restart_bytes = static_cast<std::uint64_t>(restart_count) * 4ULL;
    if (restart_bytes + 4ULL > payload.size()) {
        return slow_lookup();
    }
    const std::size_t restart_start =
        payload.size() - 4U - static_cast<std::size_t>(restart_bytes);

    const auto restart_offset = [&](std::size_t i, std::uint32_t* out) -> bool {
        return coding::DecodeFixed32(payload, restart_start + i * 4U, out);
    };
    std::uint32_t first_offset = 0U;
    if (!restart_offset(0U, &first_offset) || first_offset != 0U) {
        return slow_lookup();
    }

    // Binary search: low = first restart whose key >= target. Keys inside
    // interval i satisfy restart_key(i) <= key < restart_key(i+1), so the
    // target, if present, lives in interval (low-1), or interval 0 when low==0.
    std::size_t low = 0U;
    std::size_t high = restart_count;
    bool search_ok = true;
    while (low < high) {
        const std::size_t mid = low + (high - low) / 2U;
        std::uint32_t mid_offset = 0U;
        std::size_t probe = 0U;
        std::string probed_key;
        MemEntry probe_entry;
        if (!restart_offset(mid, &mid_offset)) {
            search_ok = false;
            break;
        }
        probe = mid_offset;
        if (!DecodeEntryAt(payload, restart_start, &probe, std::string_view{},
                           &probed_key, &probe_entry)) {
            search_ok = false;
            break;
        }
        if (probed_key < key) {
            low = mid + 1U;
        } else {
            high = mid;
        }
    }
    if (!search_ok) {
        return slow_lookup();
    }

    const std::size_t interval = low == 0U ? 0U : low - 1U;
    std::uint32_t interval_offset = 0U;
    if (!restart_offset(interval, &interval_offset)) {
        return slow_lookup();
    }
    std::size_t region_end = restart_start;
    if (interval + 1U < restart_count) {
        std::uint32_t next_offset = 0U;
        if (!restart_offset(interval + 1U, &next_offset)) {
            return slow_lookup();
        }
        region_end = next_offset;
    }

    std::size_t offset = interval_offset;
    std::string previous_key;
    while (offset < region_end) {
        std::string current_key;
        MemEntry current_entry;
        if (!DecodeEntryAt(payload, region_end, &offset, previous_key,
                           &current_key, &current_entry)) {
            break;
        }
        if (current_key > key) {
            break;
        }
        if (current_key == key && current_entry.sequence <= snapshot_sequence) {
            return GetResult{true, current_entry.tombstone, current_entry.sequence,
                             current_entry.value};
        }
        previous_key = std::move(current_key);
    }
    // Not found inside the probed interval: either genuinely absent, or the
    // fast path could not interpret something. Resolve through the validated
    // decode so the answer matches the slow path in every case.
    return slow_lookup();
}

GetResult SSTableReader::Get(std::string_view key, Status* status) const {
    return Get(key, std::numeric_limits<std::uint64_t>::max(), status);
}

GetResult SSTableReader::Get(std::string_view key,
                             std::uint64_t snapshot_sequence,
                             Status* status) const {
    if (status == nullptr) {
        return {};
    }
    *status = Status::Ok();
    if (index_.empty() || key < meta_.smallest_key || key > meta_.largest_key) {
        return {};
    }
    if (!bloom_filter_.empty() &&
        !BloomFilter().MayContain(bloom_filter_, key)) {
        return {};
    }
    const auto index_it = std::lower_bound(
        index_.begin(), index_.end(), key,
        [](const IndexEntry& entry, std::string_view target) {
            return entry.last_key < target;
        });
    if (index_it == index_.end()) {
        return {};
    }
    std::string payload;
    *status = LoadBlockPayload(*index_it, &payload);
    if (!status->ok()) {
        return {};
    }
    return GetInBlock(payload, key, snapshot_sequence, status);
}

std::size_t SSTableReader::FindBlockForKey(std::string_view key) const {
    const auto it = std::lower_bound(index_.begin(), index_.end(), key,
        [](const IndexEntry& entry, std::string_view target) { return entry.last_key < target; });
    return static_cast<std::size_t>(it - index_.begin());
}

Status SSTableReader::ReadBlockByIndex(
    std::size_t block_index,
    std::vector<std::pair<std::string, MemEntry>>* entries) const {
    if (entries == nullptr) return Status::InvalidArgument("entries output must not be null");
    if (block_index >= index_.size()) { entries->clear(); return Status::NotFound("SSTable block index out of range"); }
    return ReadBlock(index_[block_index], entries);
}

Status SSTableReader::Scan(
    std::string_view begin, std::string_view end,
    std::vector<std::pair<std::string, MemEntry>>* entries) const {
    if (entries == nullptr) {
        return Status::InvalidArgument("entries output must not be null");
    }
    entries->clear();
    if (index_.empty() || (!end.empty() && begin >= end)) {
        return Status::Ok();
    }
    if ((!end.empty() && meta_.smallest_key >= end) || meta_.largest_key < begin) {
        return Status::Ok();
    }

    auto it = std::lower_bound(
        index_.begin(), index_.end(), begin,
        [](const IndexEntry& entry, std::string_view target) {
            return entry.last_key < target;
        });
    for (; it != index_.end(); ++it) {
        std::vector<std::pair<std::string, MemEntry>> block_entries;
        Status status = ReadBlock(*it, &block_entries);
        if (!status.ok()) {
            return status;
        }
        for (auto& pair : block_entries) {
            if (pair.first < begin) {
                continue;
            }
            if (!end.empty() && pair.first >= end) {
                return Status::Ok();
            }
            entries->push_back(std::move(pair));
        }
    }
    return Status::Ok();
}

SSTableBuilder::SSTableBuilder(std::string final_path, std::string temp_path,
                               std::uint64_t file_number, SSTableOptions options,
                               int fd, std::uint64_t offset)
    : final_path_(std::move(final_path)),
      temp_path_(std::move(temp_path)),
      file_number_(file_number),
      options_(options),
      fd_(fd),
      offset_(offset),
      smallest_sequence_(std::numeric_limits<std::uint64_t>::max()),
      block_(options.restart_interval) {}

SSTableBuilder::~SSTableBuilder() {
    if (fd_ >= 0) {
        (void)::close(fd_);
    }
    if (!finished_ && !temp_path_.empty()) {
        std::error_code ec;
        fs::remove(temp_path_, ec);
    }
}

Status SSTableBuilder::Create(const std::string& final_path,
                              std::uint64_t file_number,
                              const SSTableOptions& options,
                              std::unique_ptr<SSTableBuilder>* builder) {
    if (builder == nullptr) {
        return Status::InvalidArgument("SSTable builder output must not be null");
    }
    const Status option_status = ValidateSSTableOptions(options);
    if (!option_status.ok()) {
        return option_status;
    }

    const fs::path temp = final_path + ".tmp";
    std::error_code ec;
    fs::remove(temp, ec);
    const std::string temp_path = temp.string();
    const int fd = ::open(temp_path.c_str(), O_CREAT | O_TRUNC | O_WRONLY | O_CLOEXEC,
                          0644);
    if (fd < 0) {
        return ErrnoStatus("open", temp_path);
    }

    std::string header;
    coding::PutFixed32(&header, kHeaderMagic);
    coding::PutFixed32(&header, kFormatVersion);
    coding::PutFixed32(&header, static_cast<std::uint32_t>(options.block_size));
    coding::PutFixed32(&header,
                       static_cast<std::uint32_t>(options.restart_interval));
    coding::PutFixed32(&header, Crc32c(header));
    Status status = WriteAll(fd, header, temp_path);
    if (!status.ok()) {
        (void)::close(fd);
        fs::remove(temp, ec);
        return status;
    }

    builder->reset(new SSTableBuilder(final_path, temp_path, file_number, options,
                                      fd, header.size()));
    return Status::Ok();
}

Status SSTableBuilder::FlushBlock() {
    if (block_.empty()) {
        return Status::Ok();
    }
    const std::string payload = block_.Finish();
    if (payload.size() > kMaxBlockBytes) {
        return Status::InvalidArgument("encoded DataBlock exceeds safety limit");
    }

    std::string stored_payload = payload;
    CompressionType stored_compression = CompressionType::kNone;
    if (options_.compression == CompressionType::kZstd) {
        std::string compressed(ZSTD_compressBound(payload.size()), '\0');
        const std::size_t compressed_size =
            ZSTD_compress(compressed.data(), compressed.size(), payload.data(),
                          payload.size(), options_.zstd_level);
        if (ZSTD_isError(compressed_size) != 0U) {
            return Status::Internal("SSTable Zstd block compression failed");
        }
        if (compressed_size < payload.size()) {
            compressed.resize(compressed_size);
            stored_payload = std::move(compressed);
            stored_compression = CompressionType::kZstd;
        }
    }

    Status status = WriteAll(fd_, stored_payload, temp_path_);
    if (!status.ok()) {
        return status;
    }
    std::string crc;
    coding::PutFixed32(&crc, Crc32c(stored_payload));
    status = WriteAll(fd_, crc, temp_path_);
    if (!status.ok()) {
        return status;
    }
    index_.push_back(IndexEntry{block_.last_key(), offset_,
                                static_cast<std::uint32_t>(stored_payload.size()),
                                static_cast<std::uint32_t>(payload.size()),
                                stored_compression});
    offset_ += stored_payload.size() + crc.size();
    block_ = DataBlockBuilder(options_.restart_interval);
    return Status::Ok();
}

Status SSTableBuilder::Add(std::string_view key, const MemEntry& entry) {
    if (finished_ || fd_ < 0) {
        return Status::InvalidArgument("cannot add to a finished SSTable builder");
    }
    if (key.empty()) {
        return Status::InvalidArgument("SSTable key must not be empty");
    }
    if (!last_key_.empty() &&
        (key < last_key_ || (key == last_key_ && entry.sequence >= last_sequence_))) {
        return Status::InvalidArgument(
            "SSTable entries must be ordered by user key ASC, sequence DESC");
    }

    if (!block_.empty() && key != block_.last_key() &&
        block_.EstimatedSize() >= options_.block_size) {
        Status status = FlushBlock();
        if (!status.ok()) {
            return status;
        }
    }
    Status status = block_.Add(key, entry);
    if (!status.ok()) {
        return status;
    }

    if (entry_count_ == 0U) {
        smallest_key_.assign(key);
    }
    largest_key_.assign(key);
    smallest_sequence_ = std::min(smallest_sequence_, entry.sequence);
    largest_sequence_ = std::max(largest_sequence_, entry.sequence);
    last_key_.assign(key);
    last_sequence_ = entry.sequence;
    ++entry_count_;
    return Status::Ok();
}

Status SSTableBuilder::Finish(SSTableMeta* meta) {
    if (meta == nullptr) {
        return Status::InvalidArgument("SSTable meta output must not be null");
    }
    if (finished_ || fd_ < 0) {
        return Status::InvalidArgument("SSTable builder is already finished");
    }
    if (entry_count_ == 0U) {
        return Status::InvalidArgument("cannot build an empty SSTable");
    }

    Status status = FlushBlock();
    if (!status.ok()) {
        return status;
    }

    const std::uint64_t index_offset = offset_;
    std::string index_payload;
    for (const auto& entry : index_) {
        coding::PutLengthPrefixed(&index_payload, entry.last_key);
        coding::PutFixed64(&index_payload, entry.offset);
        coding::PutFixed32(&index_payload, entry.payload_size);
        coding::PutFixed32(&index_payload, entry.uncompressed_size);
        coding::PutFixed32(
            &index_payload, static_cast<std::uint32_t>(entry.compression));
    }
    if (index_payload.size() > kMaxIndexBytes) {
        return Status::InvalidArgument("SSTable index exceeds safety limit");
    }
    status = WriteAll(fd_, index_payload, temp_path_);
    if (!status.ok()) {
        return status;
    }
    std::string index_crc;
    coding::PutFixed32(&index_crc, Crc32c(index_payload));
    status = WriteAll(fd_, index_crc, temp_path_);
    if (!status.ok()) {
        return status;
    }
    offset_ += index_payload.size() + index_crc.size();

    std::string footer;
    coding::PutFixed64(&footer, index_offset);
    coding::PutFixed64(&footer, static_cast<std::uint64_t>(index_payload.size()));
    coding::PutFixed64(&footer, entry_count_);
    coding::PutFixed64(&footer, smallest_sequence_);
    coding::PutFixed64(&footer, largest_sequence_);
    coding::PutFixed32(&footer, kFooterMagic);
    coding::PutFixed32(&footer, kFormatVersion);
    if (footer.size() != kFooterBytes) {
        return Status::Internal("SSTable footer size bug");
    }
    status = WriteAll(fd_, footer, temp_path_);
    if (!status.ok()) {
        return status;
    }
    offset_ += footer.size();

    status = SyncFile(fd_, temp_path_);
    status = CloseFd(fd_, temp_path_, status);
    fd_ = -1;
    if (!status.ok()) {
        return status;
    }
    if (::rename(temp_path_.c_str(), final_path_.c_str()) != 0) {
        return ErrnoStatus("rename", final_path_);
    }
    status = SyncDirectory(fs::path(final_path_).parent_path());
    if (!status.ok()) {
        return status;
    }

    finished_ = true;
    meta->file_number = file_number_;
    meta->path = final_path_;
    meta->file_size = offset_;
    meta->entry_count = entry_count_;
    meta->smallest_sequence = smallest_sequence_;
    meta->largest_sequence = largest_sequence_;
    meta->smallest_key = smallest_key_;
    meta->largest_key = largest_key_;
    meta->data_block_count = index_.size();
    return Status::Ok();
}

Status BuildSSTableAtomic(
    const std::string& final_path, std::uint64_t file_number,
    const std::vector<std::pair<std::string, MemEntry>>& entries,
    const SSTableOptions& options, SSTableMeta* meta) {
    if (meta == nullptr) {
        return Status::InvalidArgument("SSTable meta output must not be null");
    }
    if (entries.empty()) {
        return Status::InvalidArgument("cannot build an empty SSTable");
    }
    if (!IsInternalSorted(entries)) {
        return Status::InvalidArgument(
            "SSTable entries must be ordered by user key ASC, sequence DESC");
    }

    std::unique_ptr<SSTableBuilder> builder;
    Status status = SSTableBuilder::Create(final_path, file_number, options, &builder);
    if (!status.ok()) {
        return status;
    }
    for (const auto& [key, entry] : entries) {
        status = builder->Add(key, entry);
        if (!status.ok()) {
            return status;
        }
    }
    return builder->Finish(meta);
}

}  // namespace minikv
