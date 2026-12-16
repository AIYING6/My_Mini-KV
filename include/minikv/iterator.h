#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <queue>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "minikv/memtable.h"
#include "minikv/status.h"
#include "minikv/sstable.h"

namespace minikv {

/**
 * 内部有序迭代器。
 *
 * 迭代器暴露的是“内部记录”：user key + MemEntry(sequence/tombstone/value)。
 * 这不是最终用户 API，而是 Scan、k-way merge 和 Compaction 的共同基础。
 */
class InternalIterator {
  public:
    virtual ~InternalIterator() = default;

    virtual void SeekToFirst() = 0;
    // Reverse iteration mirrors the LevelDB Iterator contract. Containers that
    // cannot iterate backwards invalidate themselves and report an explicit
    // "not supported" status rather than silently misbehaving or leaving the
    // cursor at a stale position.
    virtual void SeekToLast() {
        unsupported_reverse_ = true;
        InvalidateForUnsupportedReverse();
    }
    virtual void Seek(std::string_view target) = 0;
    // Positions at the last entry with key <= target. The default composes the
    // two primitives every bidirectional cursor already has: Seek lands on the
    // first entry >= target, so one Prev() steps below it; if Seek ran past the
    // end instead, the last entry is the right anchor. Iterators with a direct
    // implementation (block-paged SSTables, merging heaps) override this.
    virtual void SeekForPrev(std::string_view target) {
        Seek(target);
        if (Valid()) {
            Prev();
        } else {
            SeekToLast();
        }
    }
    virtual void Next() = 0;
    virtual void Prev() {
        unsupported_reverse_ = true;
        InvalidateForUnsupportedReverse();
    }

    [[nodiscard]] virtual bool Valid() const noexcept = 0;
    [[nodiscard]] virtual std::string_view key() const noexcept = 0;
    [[nodiscard]] virtual const MemEntry& entry() const = 0;
    [[nodiscard]] virtual Status status() const = 0;

  protected:
    // Lets the base class mark the derived cursor invalid when a reverse
    // operation is rejected, so callers cannot keep reading a stale position.
    virtual void InvalidateForUnsupportedReverse() {}
    bool unsupported_reverse_{false};
};

/** 对一份已排序记录快照进行迭代。 */
class VectorIterator final : public InternalIterator {
  public:
    explicit VectorIterator(std::vector<std::pair<std::string, MemEntry>> entries);

    void SeekToFirst() override;
    void SeekToLast() override;
    void Seek(std::string_view target) override;
    void Next() override;
    void Prev() override;

    [[nodiscard]] bool Valid() const noexcept override;
    [[nodiscard]] std::string_view key() const noexcept override;
    [[nodiscard]] virtual const MemEntry& entry() const override;
    [[nodiscard]] Status status() const override {
        return unsupported_reverse_
                   ? Status::Internal("reverse iteration is not supported here")
                   : Status::Ok();
    }

  private:
    std::vector<std::pair<std::string, MemEntry>> entries_;
    std::size_t index_{0U};
    // Distinguishes the "before first" position produced by Prev past the
    // start from the "past the end" position. Next() must resume from the
    // former, but is a no-op at the latter (LevelDB Iterator contract).
    bool before_first_{false};
};

/**
 * k-way merge：把多个“按 key 升序”的迭代器合成一个逻辑迭代器。
 *
 * 同一 user key 如果同时出现在多个子迭代器里，只输出 sequence 最大的版本；
 * 其他旧版本会在一次 Next 准备过程中一起被消费掉。
 */
class MergingIterator final : public InternalIterator {
  public:
    explicit MergingIterator(std::vector<std::unique_ptr<InternalIterator>> children);

    void SeekToFirst() override;
    void SeekToLast() override;
    void Seek(std::string_view target) override;
    // Re-positions every child to the last entry with key <= target and
    // rebuilds the reverse heap from there.
    void SeekForPrev(std::string_view target) override;
    void Next() override;
    void Prev() override;

    [[nodiscard]] bool Valid() const noexcept override { return valid_; }
    [[nodiscard]] std::string_view key() const noexcept override { return current_key_; }
    [[nodiscard]] const MemEntry& entry() const override { return current_entry_; }
    [[nodiscard]] Status status() const override { return status_; }

  private:
    struct HeapNode {
        std::size_t child_index{0U};
        std::string key;
        std::uint64_t sequence{0U};
    };
    // Forward: smallest key on top. Reverse: largest key on top.
    struct HeapGreater {
        bool operator()(const HeapNode& lhs, const HeapNode& rhs) const noexcept;
    };
    struct HeapLess {
        bool operator()(const HeapNode& lhs, const HeapNode& rhs) const noexcept;
    };
    using ForwardHeap = std::priority_queue<HeapNode, std::vector<HeapNode>, HeapGreater>;
    using ReverseHeap = std::priority_queue<HeapNode, std::vector<HeapNode>, HeapLess>;

    void RebuildHeap();
    void PrepareNext();
    void PreparePrev();
    void PushIfValid(std::size_t child_index);

    std::vector<std::unique_ptr<InternalIterator>> children_;
    ForwardHeap forward_heap_;
    ReverseHeap reverse_heap_;
    bool reverse_{false};
    bool valid_{false};
    std::string current_key_;
    MemEntry current_entry_;
    Status status_;
};

/**
 * 多版本 k-way merge。与 MergingIterator 不同，它不会把同一 user key
 * 的旧版本折叠掉，而是严格按 (key 升序, sequence 降序) 输出全部版本。
 * Snapshot-safe Compaction 使用它来决定哪些历史版本还能被回收。
 */
class VersionedMergingIterator final : public InternalIterator {
  public:
    explicit VersionedMergingIterator(
        std::vector<std::unique_ptr<InternalIterator>> children);

    void SeekToFirst() override;
    void SeekToLast() override;
    void Seek(std::string_view target) override;
    void SeekForPrev(std::string_view target) override;
    void Next() override;
    void Prev() override;

    [[nodiscard]] bool Valid() const noexcept override { return valid_; }
    [[nodiscard]] std::string_view key() const noexcept override { return current_key_; }
    [[nodiscard]] const MemEntry& entry() const override { return current_entry_; }
    [[nodiscard]] Status status() const override { return status_; }

  private:
    struct HeapNode {
        std::size_t child_index{0U};
        std::string key;
        std::uint64_t sequence{0U};
    };
    // Forward: (key ASC, sequence DESC). Reverse: (key DESC, sequence ASC),
    // i.e. the exact mirror so a reverse walk emits the same records in the
    // opposite order.
    struct HeapGreater {
        bool operator()(const HeapNode& lhs, const HeapNode& rhs) const noexcept;
    };
    struct HeapLess {
        bool operator()(const HeapNode& lhs, const HeapNode& rhs) const noexcept;
    };
    using ForwardHeap = std::priority_queue<HeapNode, std::vector<HeapNode>, HeapGreater>;
    using ReverseHeap = std::priority_queue<HeapNode, std::vector<HeapNode>, HeapLess>;

    void RebuildHeap();
    void PrepareCurrent();
    void PushIfValid(std::size_t child_index);
    void StepCurrentForward();
    void StepCurrentBackward();

    std::vector<std::unique_ptr<InternalIterator>> children_;
    ForwardHeap forward_heap_;
    ReverseHeap reverse_heap_;
    bool reverse_{false};
    bool valid_{false};
    std::size_t current_child_{0U};
    std::string current_key_;
    MemEntry current_entry_;
    Status status_;
};


class SSTableIterator final : public InternalIterator {
 public:
  explicit SSTableIterator(std::shared_ptr<SSTableReader> reader);
  void SeekToFirst() override; void SeekToLast() override;
  void Seek(std::string_view target) override; void Next() override; void Prev() override;
  [[nodiscard]] bool Valid() const noexcept override { return valid_; }
  [[nodiscard]] std::string_view key() const noexcept override;
  [[nodiscard]] const MemEntry& entry() const override;
  [[nodiscard]] Status status() const override { return status_; }
  [[nodiscard]] std::size_t loaded_block_count() const noexcept { return loaded_block_count_; }
 private:
  void LoadBlock(std::size_t index); void Normalize();
  std::shared_ptr<SSTableReader> reader_; std::vector<std::pair<std::string,MemEntry>> block_;
  std::size_t block_index_{0U}; std::size_t entry_index_{0U}; std::size_t loaded_block_count_{0U}; bool valid_{false}; Status status_;
  bool before_first_{false};
};

class SnapshotFilterIterator final : public InternalIterator {
 public:
  SnapshotFilterIterator(std::unique_ptr<InternalIterator> child,std::uint64_t snapshot_sequence);
  void SeekToFirst() override; void SeekToLast() override;
  void Seek(std::string_view target) override;
  void Next() override; void Prev() override;
  [[nodiscard]] bool Valid() const noexcept override { return valid_; }
  [[nodiscard]] std::string_view key() const noexcept override { return key_; }
  [[nodiscard]] const MemEntry& entry() const override { return entry_; }
  [[nodiscard]] Status status() const override {
      if (!status_.ok()) return status_;
      return child_->status();
  }
 private:
  // Advances the child in the current direction until it lands on an entry
  // visible to snapshot_, or runs out.
  void Prepare(); void PrepareReverse();
  std::unique_ptr<InternalIterator> child_;std::uint64_t snapshot_;bool valid_{false};bool reverse_{false};std::string key_;MemEntry entry_;Status status_;
};

}  // namespace minikv
