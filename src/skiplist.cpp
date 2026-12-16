#include "minikv/skiplist.h"

#include <new>

namespace minikv {

SkipList::Node* SkipList::NewNode(std::string key, MemEntry entry, int height) {
    auto** next = static_cast<Node**>(arena_.AllocateAligned(
        sizeof(Node*) * static_cast<std::size_t>(height), alignof(Node*)));
    for (int level = 0; level < height; ++level) {
        next[level] = nullptr;
    }
    void* memory = arena_.AllocateAligned(sizeof(Node), alignof(Node));
    return new (memory) Node(std::move(key), std::move(entry), next, height);
}

SkipList::SkipList() { head_ = NewNode("", MemEntry{}, kMaxHeight); }

SkipList::~SkipList() {
    Node* node = head_;
    while (node != nullptr) {
        Node* next = node->next[0];
        node->~Node();
        node = next;
    }
}

int SkipList::RandomHeight() {
    auto next_random = [this] {
        std::uint32_t value = random_state_;
        value ^= value << 13U;
        value ^= value >> 17U;
        value ^= value << 5U;
        random_state_ = value;
        return value;
    };

    int result = 1;
    while (result < kMaxHeight && (next_random() & 0x3U) == 0U) {
        ++result;
    }
    return result;
}

bool SkipList::ComesBefore(const Node& node, std::string_view key,
                           std::uint64_t sequence) noexcept {
    if (node.key != key) {
        return node.key < key;
    }
    return node.entry.sequence > sequence;
}

SkipList::Node* SkipList::FindGreaterOrEqual(
    std::string_view key, std::uint64_t sequence,
    std::vector<Node*>* previous) const {
    Node* current = head_;
    int level = height_ - 1;
    for (;;) {
        Node* next = current->next[level];
        if (next != nullptr && ComesBefore(*next, key, sequence)) {
            current = next;
            continue;
        }
        if (previous != nullptr) {
            (*previous)[static_cast<std::size_t>(level)] = current;
        }
        if (level == 0) {
            return next;
        }
        --level;
    }
}

void SkipList::Put(std::string key, MemEntry entry) {
    const bool new_user_key = Get(key) == nullptr;
    std::vector<Node*> previous(static_cast<std::size_t>(kMaxHeight), nullptr);
    Node* found = FindGreaterOrEqual(key, entry.sequence, &previous);
    if (found != nullptr && found->key == key &&
        found->entry.sequence == entry.sequence) {
        found->entry = std::move(entry);
        return;
    }

    const int node_height = RandomHeight();
    if (node_height > height_) {
        for (int level = height_; level < node_height; ++level) {
            previous[static_cast<std::size_t>(level)] = head_;
        }
        height_ = node_height;
    }

    Node* node = NewNode(std::move(key), std::move(entry), node_height);
    for (int level = 0; level < node_height; ++level) {
        node->next[level] = previous[static_cast<std::size_t>(level)]->next[level];
        previous[static_cast<std::size_t>(level)]->next[level] = node;
    }
    ++version_count_;
    if (new_user_key) {
        ++user_key_count_;
    }
}

const MemEntry* SkipList::Get(std::string_view key,
                              std::uint64_t snapshot_sequence) const {
    Node* node = FindGreaterOrEqual(key, snapshot_sequence);
    if (node == nullptr || node->key != key ||
        node->entry.sequence > snapshot_sequence) {
        return nullptr;
    }
    return &node->entry;
}

std::vector<std::pair<std::string, MemEntry>> SkipList::Scan(
    std::string_view begin, std::string_view end,
    std::uint64_t snapshot_sequence, std::size_t limit) const {
    std::vector<std::pair<std::string, MemEntry>> result;
    Node* node = FindGreaterOrEqual(begin, std::numeric_limits<std::uint64_t>::max());
    while (node != nullptr) {
        if (!end.empty() && node->key >= end) {
            break;
        }

        const std::string current_key = node->key;
        const MemEntry* visible = nullptr;
        while (node != nullptr && node->key == current_key) {
            if (visible == nullptr && node->entry.sequence <= snapshot_sequence) {
                visible = &node->entry;
            }
            node = node->next[0];
        }
        if (visible != nullptr) {
            result.emplace_back(current_key, *visible);
            if (limit != 0U && result.size() >= limit) {
                break;
            }
        }
    }
    return result;
}

std::vector<std::pair<std::string, MemEntry>> SkipList::AllVersions() const {
    std::vector<std::pair<std::string, MemEntry>> result;
    result.reserve(version_count_);
    Node* node = head_->next[0];
    while (node != nullptr) {
        result.emplace_back(node->key, node->entry);
        node = node->next[0];
    }
    return result;
}

}  // namespace minikv
