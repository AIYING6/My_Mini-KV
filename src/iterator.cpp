#include "minikv/iterator.h"

#include <algorithm>
#include <stdexcept>

namespace minikv {

VectorIterator::VectorIterator(
    std::vector<std::pair<std::string, MemEntry>> entries)
    : entries_(std::move(entries)) {}

void VectorIterator::SeekToFirst() {
    unsupported_reverse_ = false;
    before_first_ = false;
    index_ = 0U;
}

void VectorIterator::SeekToLast() {
    unsupported_reverse_ = false;
    before_first_ = false;
    index_ = entries_.empty() ? 0U : entries_.size() - 1U;
}

void VectorIterator::Seek(std::string_view target) {
    unsupported_reverse_ = false;
    before_first_ = false;
    const auto it = std::lower_bound(
        entries_.begin(), entries_.end(), target,
        [](const auto& item, std::string_view value) { return item.first < value; });
    index_ = static_cast<std::size_t>(std::distance(entries_.begin(), it));
}

void VectorIterator::Next() {
    if (before_first_) {
        // LevelDB contract: Next from the before-first position lands on the
        // first entry, if any.
        before_first_ = false;
        index_ = 0U;
        return;
    }
    if (Valid()) {
        ++index_;
    }
}

void VectorIterator::Prev() {
    unsupported_reverse_ = false;
    if (before_first_ || index_ == 0U) {
        before_first_ = true;
        index_ = 0U;
        return;
    }
    if (index_ >= entries_.size()) {
        // Past-the-end: Prev lands on the last entry.
        index_ = entries_.size() - 1U;
        return;
    }
    --index_;
}

bool VectorIterator::Valid() const noexcept {
    return !before_first_ && index_ < entries_.size();
}

std::string_view VectorIterator::key() const noexcept {
    return Valid() ? std::string_view(entries_[index_].first) : std::string_view{};
}

const MemEntry& VectorIterator::entry() const {
    if (!Valid()) {
        throw std::out_of_range("VectorIterator has no current record");
    }
    return entries_[index_].second;
}

MergingIterator::MergingIterator(
    std::vector<std::unique_ptr<InternalIterator>> children)
    : children_(std::move(children)) {
    SeekToFirst();
}

bool MergingIterator::HeapGreater::operator()(
    const HeapNode& lhs, const HeapNode& rhs) const noexcept {
    if (lhs.key != rhs.key) {
        return lhs.key > rhs.key;  // smallest key on top
    }
    if (lhs.sequence != rhs.sequence) {
        return lhs.sequence < rhs.sequence;  // then newest version on top
    }
    return lhs.child_index > rhs.child_index;
}

bool MergingIterator::HeapLess::operator()(
    const HeapNode& lhs, const HeapNode& rhs) const noexcept {
    if (lhs.key != rhs.key) {
        return lhs.key < rhs.key;  // largest key on top
    }
    if (lhs.sequence != rhs.sequence) {
        return lhs.sequence > rhs.sequence;  // then oldest version on top
    }
    return lhs.child_index < rhs.child_index;
}

void MergingIterator::PushIfValid(std::size_t child_index) {
    auto& child = children_[child_index];
    const Status child_status = child->status();
    if (!child_status.ok()) {
        status_ = child_status;
        return;
    }
    if (child->Valid()) {
        HeapNode node{child_index, std::string(child->key()),
                      child->entry().sequence};
        if (reverse_) {
            reverse_heap_.push(std::move(node));
        } else {
            forward_heap_.push(std::move(node));
        }
    }
}

void MergingIterator::RebuildHeap() {
    forward_heap_ = ForwardHeap{};
    reverse_heap_ = ReverseHeap{};
    status_ = Status::Ok();
    for (std::size_t i = 0U; i < children_.size(); ++i) {
        PushIfValid(i);
        if (!status_.ok()) {
            break;
        }
    }
}

void MergingIterator::PrepareNext() {
    valid_ = false;
    current_key_.clear();
    if (!status_.ok() || forward_heap_.empty()) {
        return;
    }

    const std::string target_key = forward_heap_.top().key;
    bool have_winner = false;
    MemEntry winner;

    // Consume every child currently pointing at the same user key so the
    // caller sees exactly one (newest) version per key.
    while (!forward_heap_.empty() && forward_heap_.top().key == target_key) {
        const HeapNode node = forward_heap_.top();
        forward_heap_.pop();
        auto& child = children_[node.child_index];
        const MemEntry candidate = child->entry();
        if (!have_winner || candidate.sequence > winner.sequence) {
            winner = candidate;
            have_winner = true;
        }
        child->Next();
        PushIfValid(node.child_index);
        if (!status_.ok()) {
            return;
        }
    }

    if (have_winner) {
        current_key_ = target_key;
        current_entry_ = std::move(winner);
        valid_ = true;
    }
}

void MergingIterator::PreparePrev() {
    valid_ = false;
    current_key_.clear();
    if (!status_.ok() || reverse_heap_.empty()) {
        return;
    }

    // In the reverse heap the largest key is on top and, within one key, the
    // oldest version is on top. Walk all versions of that key so the caller
    // again sees a single (newest) version, then step each child backwards.
    const std::string target_key = reverse_heap_.top().key;
    bool have_winner = false;
    MemEntry winner;

    while (!reverse_heap_.empty() && reverse_heap_.top().key == target_key) {
        const HeapNode node = reverse_heap_.top();
        reverse_heap_.pop();
        auto& child = children_[node.child_index];
        const MemEntry candidate = child->entry();
        if (!have_winner || candidate.sequence > winner.sequence) {
            winner = candidate;
            have_winner = true;
        }
        child->Prev();
        PushIfValid(node.child_index);
        if (!status_.ok()) {
            return;
        }
    }

    if (have_winner) {
        current_key_ = target_key;
        current_entry_ = std::move(winner);
        valid_ = true;
    }
}

void MergingIterator::SeekToFirst() {
    reverse_ = false;
    unsupported_reverse_ = false;
    for (auto& child : children_) {
        child->SeekToFirst();
    }
    RebuildHeap();
    PrepareNext();
}

void MergingIterator::SeekToLast() {
    reverse_ = true;
    unsupported_reverse_ = false;
    for (auto& child : children_) {
        child->SeekToLast();
    }
    RebuildHeap();
    PreparePrev();
}

void MergingIterator::SeekForPrev(std::string_view target) {
    // Position every child at the last entry strictly below `target`, then
    // let PreparePrev emit the greatest such key. Seek() lands on the first
    // entry >= target, so one Prev() moves below it; if Seek() ran past the
    // end instead, the last entry is the right anchor.
    reverse_ = true;
    unsupported_reverse_ = false;
    for (auto& child : children_) {
        child->Seek(target);
        if (child->Valid()) {
            child->Prev();
        } else {
            child->SeekToLast();
        }
    }
    RebuildHeap();
    PreparePrev();
}

void MergingIterator::Seek(std::string_view target) {
    reverse_ = false;
    unsupported_reverse_ = false;
    for (auto& child : children_) {
        child->Seek(target);
    }
    RebuildHeap();
    PrepareNext();
}

void MergingIterator::Next() {
    if (!valid_) {
        // Resuming after a reverse walk hit the beginning: re-anchor forward.
        if (reverse_ && status_.ok()) {
            SeekToFirst();
        }
        return;
    }
    if (reverse_) {
        // Direction switch: re-anchor forward just past the current key.
        const std::string anchor = current_key_;
        Seek(anchor);
        // Skip every version of the anchor key so the first Next() past the
        // switch lands strictly after it.
        while (valid_ && current_key_ == anchor) {
            PrepareNext();
        }
        return;
    }
    PrepareNext();
}

void MergingIterator::Prev() {
    if (!valid_) {
        if (!reverse_ && status_.ok()) {
            SeekToLast();
        }
        return;
    }
    if (!reverse_) {
        // Direction switch: re-anchor in reverse just below the current key.
        SeekForPrev(current_key_);
        return;
    }
    PreparePrev();
}

// ---------------------------------------------------------------------------
// VersionedMergingIterator
// ---------------------------------------------------------------------------

bool VersionedMergingIterator::HeapGreater::operator()(
    const HeapNode& lhs, const HeapNode& rhs) const noexcept {
    if (lhs.key != rhs.key) {
        return lhs.key > rhs.key;
    }
    if (lhs.sequence != rhs.sequence) {
        return lhs.sequence < rhs.sequence;
    }
    return lhs.child_index > rhs.child_index;
}

bool VersionedMergingIterator::HeapLess::operator()(
    const HeapNode& lhs, const HeapNode& rhs) const noexcept {
    // Exact mirror of HeapGreater.
    if (lhs.key != rhs.key) {
        return lhs.key < rhs.key;
    }
    if (lhs.sequence != rhs.sequence) {
        return lhs.sequence > rhs.sequence;
    }
    return lhs.child_index < rhs.child_index;
}

VersionedMergingIterator::VersionedMergingIterator(
    std::vector<std::unique_ptr<InternalIterator>> children)
    : children_(std::move(children)) {
    SeekToFirst();
}

void VersionedMergingIterator::PushIfValid(std::size_t child_index) {
    auto& child = children_[child_index];
    const Status child_status = child->status();
    if (!child_status.ok()) {
        status_ = child_status;
        return;
    }
    if (child->Valid()) {
        HeapNode node{child_index, std::string(child->key()),
                      child->entry().sequence};
        if (reverse_) {
            reverse_heap_.push(std::move(node));
        } else {
            forward_heap_.push(std::move(node));
        }
    }
}

void VersionedMergingIterator::RebuildHeap() {
    forward_heap_ = ForwardHeap{};
    reverse_heap_ = ReverseHeap{};
    status_ = Status::Ok();
    for (std::size_t i = 0U; i < children_.size(); ++i) {
        PushIfValid(i);
        if (!status_.ok()) {
            break;
        }
    }
}

void VersionedMergingIterator::PrepareCurrent() {
    valid_ = false;
    current_key_.clear();
    if (!status_.ok()) {
        return;
    }
    if (reverse_ ? reverse_heap_.empty() : forward_heap_.empty()) {
        return;
    }
    const HeapNode& top = reverse_ ? reverse_heap_.top() : forward_heap_.top();
    current_child_ = top.child_index;
    current_key_ = top.key;
    current_entry_ = children_[current_child_]->entry();
    valid_ = true;
}

void VersionedMergingIterator::SeekToFirst() {
    reverse_ = false;
    unsupported_reverse_ = false;
    for (auto& child : children_) {
        child->SeekToFirst();
    }
    RebuildHeap();
    PrepareCurrent();
}

void VersionedMergingIterator::SeekToLast() {
    reverse_ = true;
    unsupported_reverse_ = false;
    for (auto& child : children_) {
        child->SeekToLast();
    }
    RebuildHeap();
    PrepareCurrent();
}

void VersionedMergingIterator::SeekForPrev(std::string_view target) {
    reverse_ = true;
    unsupported_reverse_ = false;
    for (auto& child : children_) {
        child->Seek(target);
        if (child->Valid()) {
            child->Prev();
        } else {
            child->SeekToLast();
        }
    }
    RebuildHeap();
    PrepareCurrent();
}

void VersionedMergingIterator::Seek(std::string_view target) {
    reverse_ = false;
    unsupported_reverse_ = false;
    for (auto& child : children_) {
        child->Seek(target);
    }
    RebuildHeap();
    PrepareCurrent();
}

void VersionedMergingIterator::Next() {
    if (!valid_) {
        if (reverse_ && status_.ok()) {
            SeekToFirst();
        }
        return;
    }
    if (reverse_) {
        // Direction switch: re-anchor forward on the current record.
        const std::string anchor_key = current_key_;
        const std::uint64_t anchor_seq = current_entry_.sequence;
        Seek(anchor_key);
        while (valid_ && current_key_ == anchor_key &&
               current_entry_.sequence >= anchor_seq) {
            StepCurrentForward();
        }
        return;
    }
    StepCurrentForward();
}

void VersionedMergingIterator::StepCurrentForward() {
    if (!valid_ || forward_heap_.empty()) {
        return;
    }
    const HeapNode node = forward_heap_.top();
    forward_heap_.pop();
    auto& child = children_[node.child_index];
    child->Next();
    PushIfValid(node.child_index);
    PrepareCurrent();
}

void VersionedMergingIterator::StepCurrentBackward() {
    if (!valid_ || reverse_heap_.empty()) {
        return;
    }
    const HeapNode node = reverse_heap_.top();
    reverse_heap_.pop();
    auto& child = children_[node.child_index];
    child->Prev();
    PushIfValid(node.child_index);
    PrepareCurrent();
}

void VersionedMergingIterator::Prev() {
    if (!valid_) {
        if (!reverse_ && status_.ok()) {
            SeekToLast();
        }
        return;
    }
    if (!reverse_) {
        SeekForPrev(current_key_);
        return;
    }
    StepCurrentBackward();
}

SSTableIterator::SSTableIterator(std::shared_ptr<SSTableReader> reader)
    : reader_(std::move(reader)), status_(Status::Ok()) {
    SeekToFirst();
}

void SSTableIterator::LoadBlock(std::size_t index) {
    block_.clear();
    entry_index_ = 0U;
    block_index_ = index;
    valid_ = false;
    if (!reader_ || index >= reader_->block_count()) {
        return;
    }
    status_ = reader_->ReadBlockByIndex(index, &block_);
    if (!status_.ok()) {
        return;
    }
    ++loaded_block_count_;
}

void SSTableIterator::Normalize() {
    while (status_.ok() && reader_ && block_index_ < reader_->block_count()) {
        if (entry_index_ < block_.size()) {
            valid_ = true;
            return;
        }

        const std::size_t next_block = block_index_ + 1U;
        if (next_block >= reader_->block_count()) {
            break;
        }
        LoadBlock(next_block);
        if (!status_.ok()) {
            return;
        }
    }
    valid_ = false;
}

void SSTableIterator::SeekToFirst() {
    status_ = Status::Ok();
    loaded_block_count_ = 0U;
    before_first_ = false;
    LoadBlock(0U);
    Normalize();
}

void SSTableIterator::Seek(std::string_view target) {
    status_ = Status::Ok();
    loaded_block_count_ = 0U;
    before_first_ = false;
    if (!reader_) {
        valid_ = false;
        return;
    }

    const std::size_t index = reader_->FindBlockForKey(target);
    LoadBlock(index);
    if (!status_.ok()) {
        return;
    }

    const auto iterator = std::lower_bound(
        block_.begin(), block_.end(), target,
        [](const auto& entry, std::string_view value) {
            return entry.first < value;
        });
    entry_index_ = static_cast<std::size_t>(iterator - block_.begin());
    Normalize();
}

void SSTableIterator::SeekToLast() {
    status_ = Status::Ok();
    loaded_block_count_ = 0U;
    before_first_ = false;
    if (!reader_ || reader_->block_count() == 0U) {
        valid_ = false;
        return;
    }
    LoadBlock(reader_->block_count() - 1U);
    if (!status_.ok()) {
        return;
    }
    // The last block may be empty in a malformed table; walk backwards until a
    // non-empty block is found.
    while (status_.ok() && block_.empty() && block_index_ > 0U) {
        LoadBlock(block_index_ - 1U);
    }
    entry_index_ = block_.empty() ? 0U : block_.size() - 1U;
    valid_ = !block_.empty();
}

void SSTableIterator::Prev() {
    if (!valid_) {
        return;
    }
    if (entry_index_ > 0U) {
        --entry_index_;
        return;
    }
    if (block_index_ == 0U) {
        // Before-first position: Next() must resume from the first entry.
        valid_ = false;
        before_first_ = true;
        return;
    }
    LoadBlock(block_index_ - 1U);
    if (!status_.ok()) {
        valid_ = false;
        return;
    }
    while (status_.ok() && block_.empty() && block_index_ > 0U) {
        LoadBlock(block_index_ - 1U);
    }
    if (block_.empty()) {
        valid_ = false;
        return;
    }
    entry_index_ = block_.size() - 1U;
    valid_ = true;
}

void SSTableIterator::Next() {
    if (before_first_) {
        // Resume from the first entry (LevelDB Iterator contract).
        before_first_ = false;
        SeekToFirst();
        return;
    }
    if (!valid_) {
        return;
    }
    ++entry_index_;
    Normalize();
}

std::string_view SSTableIterator::key() const noexcept {
    return valid_ ? std::string_view(block_[entry_index_].first) : std::string_view{};
}

const MemEntry& SSTableIterator::entry() const {
    return block_[entry_index_].second;
}

SnapshotFilterIterator::SnapshotFilterIterator(
    std::unique_ptr<InternalIterator> child, std::uint64_t snapshot_sequence)
    : child_(std::move(child)),
      snapshot_(snapshot_sequence),
      status_(Status::Ok()) {
    SeekToFirst();
}

void SnapshotFilterIterator::SeekToFirst() {
    reverse_ = false;
    unsupported_reverse_ = false;
    child_->SeekToFirst();
    Prepare();
}

void SnapshotFilterIterator::SeekToLast() {
    reverse_ = true;
    unsupported_reverse_ = false;
    child_->SeekToLast();
    PrepareReverse();
}

void SnapshotFilterIterator::Seek(std::string_view target) {
    reverse_ = false;
    unsupported_reverse_ = false;
    child_->Seek(target);
    Prepare();
}

void SnapshotFilterIterator::Next() {
    if (!valid_) {
        // Past the end, or resuming after a reverse walk reached the start.
        if (reverse_ && status_.ok()) {
            SeekToFirst();
        }
        return;
    }
    if (reverse_) {
        // Direction switch: re-anchor forward on the current key, then skip
        // every version of it so the first output is strictly greater.
        const std::string anchor = key_;
        Seek(anchor);
        while (valid_ && key_ == anchor) {
            Prepare();
        }
        return;
    }
    Prepare();
}

void SnapshotFilterIterator::Prev() {
    if (!valid_) {
        if (!reverse_ && status_.ok()) {
            SeekToLast();
        }
        return;
    }
    if (!reverse_) {
        // Direction switch: re-anchor in reverse just below the current key.
        reverse_ = true;
        child_->Seek(key_);
        if (child_->Valid()) {
            child_->Prev();
        } else {
            child_->SeekToLast();
        }
        PrepareReverse();
        return;
    }
    PrepareReverse();
}

// Forward: the child is positioned somewhere inside/at the start of the next
// key's version run. Consume the whole run for each key until one has a
// version visible to the snapshot.
void SnapshotFilterIterator::Prepare() {
    valid_ = false;
    if (!child_) {
        status_ = Status::Internal("snapshot filter child missing");
        return;
    }
    if (!child_->status().ok()) {
        status_ = child_->status();
        return;
    }

    while (child_->Valid()) {
        std::string current_key(child_->key());
        bool selected = false;
        MemEntry chosen;
        while (child_->Valid() && child_->key() == current_key) {
            if (!selected && child_->entry().sequence <= snapshot_) {
                chosen = child_->entry();
                selected = true;
            }
            child_->Next();
            if (!child_->status().ok()) {
                status_ = child_->status();
                return;
            }
        }
        if (selected) {
            key_ = std::move(current_key);
            entry_ = std::move(chosen);
            valid_ = true;
            return;
        }
    }
    status_ = child_->status();
}

// Reverse: the child is positioned somewhere inside/at the end of a key's
// version run. Consume the whole run backwards until one has a version
// visible to the snapshot. Leaves the child strictly before the emitted key.
void SnapshotFilterIterator::PrepareReverse() {
    valid_ = false;
    if (!child_) {
        status_ = Status::Internal("snapshot filter child missing");
        return;
    }
    if (!child_->status().ok()) {
        status_ = child_->status();
        return;
    }

    while (child_->Valid()) {
        std::string current_key(child_->key());
        bool selected = false;
        MemEntry chosen;
        // Reverse iteration presents a key's versions oldest-first, so the
        // first visible one is NOT necessarily the newest visible one. Scan
        // the whole run and keep the greatest sequence <= snapshot_.
        while (child_->Valid() && child_->key() == current_key) {
            const MemEntry& candidate = child_->entry();
            if (candidate.sequence <= snapshot_ &&
                (!selected || candidate.sequence > chosen.sequence)) {
                chosen = candidate;
                selected = true;
            }
            child_->Prev();
            if (!child_->status().ok()) {
                status_ = child_->status();
                return;
            }
        }
        if (selected) {
            key_ = std::move(current_key);
            entry_ = std::move(chosen);
            valid_ = true;
            return;
        }
    }
    status_ = child_->status();
}

}  // namespace minikv
