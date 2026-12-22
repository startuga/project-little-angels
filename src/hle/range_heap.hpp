#pragma once

#include "common/types.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <vector>

namespace b2::hle {

// Range allocator with segregated free lists and O(1) coalescing.
//
// The metadata lives outside the managed range, so the same code serves guest memory (StandardAllocator) and plain ID
// ranges (NumberLineAllocator), and out-of-bounds guest writes cannot corrupt it. Blocks are linked in address order
// to find the neighbours of a freed block, and a hash table maps user addresses to blocks. After warm-up no operation
// touches the host heap. Not thread-safe: callers hold their own lock.
//
// Policy provides:
//   kNumBuckets       number of free lists, a multiple of 64
//   kPrefix           space reserved before every user address
//   kKeyShift         user addresses are multiples of (1 << kKeyShift) and fit in 32 bits once shifted
//   bucket_of(len)    free list for a block of that length; must not decrease as len grows
template <typename Policy>
class RangeHeap {
public:
    void reset() {
        nodes_.clear();
        spare_node_ = kNone;
        first_node_ = kNone;
        for (auto& b : buckets_) b.clear();
        nonempty_.fill(0ULL);
        total_free_ = 0;
        num_allocs_ = 0;
        table_.assign(kMinTableSize, Slot{});
        table_shift_ = 32u - static_cast<u32>(std::countr_zero(kMinTableSize));
    }

    // Make [start, start + len) available. Returns false if it overlaps a range that was added before.
    bool add_range(u64 start, u64 len) {
        if (len == 0) return true;
        u32 prev = kNone;
        u32 next = first_node_;
        while (next != kNone && nodes_[next].start < start) {
            prev = next;
            next = nodes_[next].next;
        }
        if (prev != kNone && nodes_[prev].start + nodes_[prev].len > start) return false;
        if (next != kNone && start + len > nodes_[next].start) return false;
        push_free(insert_node(prev, next, start, len));
        return true;
    }

    // `align` must not be zero.
    bool alloc(u64 size, u64 align, u64& out_addr) {
        if (size > total_free_) return false;  // also keeps the sums below from overflowing
        const u64 need = size + Policy::kPrefix;
        const u32 b_min = Policy::bucket_of(need);
        const u32 b_worst = Policy::bucket_of(need + align - 1u);

        // 1. A few candidates from the tightest list, to limit fragmentation
        const std::size_t tries = std::min<std::size_t>(buckets_[b_min].size(), 4u);
        for (std::size_t i = 0; i < tries; ++i) {
            if (try_carve(buckets_[b_min][buckets_[b_min].size() - 1u - i], need, align, out_addr)) return true;
        }
        // 2. Any block from a list where every block is large enough
        const u32 b_fit = first_nonempty(b_worst + 1u);
        if (b_fit < Policy::kNumBuckets && try_carve(buckets_[b_fit].back(), need, align, out_addr)) return true;
        // 3. Nearly full: look at every block that might still fit
        for (u32 b = b_min; b <= b_worst; ++b) {
            for (std::size_t i = buckets_[b].size(); i > 0; --i) {
                if (try_carve(buckets_[b][i - 1u], need, align, out_addr)) return true;
            }
        }
        return false;
    }

    // Returns false if `addr` is not an allocated address.
    bool free(u64 addr) {
        const std::size_t slot = find_slot(addr);
        if (slot == kNoSlot) return false;
        const u32 idx = table_[slot].node;
        erase_slot(slot);

        const u32 next = nodes_[idx].next;
        if (next != kNone && is_free(next) && nodes_[idx].start + nodes_[idx].len == nodes_[next].start) {
            remove_free(next);
            nodes_[idx].len += nodes_[next].len;
            remove_node(next);
        }
        const u32 prev = nodes_[idx].prev;
        if (prev != kNone && is_free(prev) && nodes_[prev].start + nodes_[prev].len == nodes_[idx].start) {
            remove_free(prev);
            nodes_[idx].start = nodes_[prev].start;
            nodes_[idx].len += nodes_[prev].len;
            remove_node(prev);
        }
        push_free(idx);
        return true;
    }

    // Usable size of an allocated address, or 0.
    u64 size_of(u64 addr) const {
        const std::size_t slot = find_slot(addr);
        return (slot != kNoSlot) ? nodes_[table_[slot].node].len - Policy::kPrefix : 0ULL;
    }

    // Largest size that alloc() can satisfy with minimal alignment.
    u64 largest_free() const {
        for (std::size_t w = nonempty_.size(); w > 0; --w) {
            if (nonempty_[w - 1u] == 0ULL) continue;
            const std::size_t b = (w - 1u) * 64u + 63u - static_cast<std::size_t>(std::countl_zero(nonempty_[w - 1u]));
            u64 best = 0;
            for (const u32 idx : buckets_[b]) best = std::max(best, nodes_[idx].len);
            return (best > Policy::kPrefix) ? best - Policy::kPrefix : 0ULL;
        }
        return 0ULL;
    }

    u64 total_free() const { return total_free_; }

private:
    static constexpr u32 kNone = 0xFFFFFFFFu;
    static constexpr u32 kAllocated = 0xFFFFFFFFu;  // Node::bucket of a block that is in use
    static constexpr std::size_t kNoSlot = ~std::size_t{0};
    static constexpr std::size_t kMinTableSize = 256;
    static_assert(Policy::kNumBuckets % 64u == 0u);

    struct Node {
        u64 start = 0;
        u64 len = 0;
        u32 prev = kNone;  // neighbours in address order
        u32 next = kNone;
        u32 bucket = kAllocated;
        u32 slot = 0;  // position in buckets_[bucket]
    };
    struct Slot {
        u32 tag = 0;
        u32 node = kNone;
    };

    bool is_free(u32 idx) const { return nodes_[idx].bucket != kAllocated; }

    // ---- Blocks in address order ----

    u32 insert_node(u32 prev, u32 next, u64 start, u64 len) {
        u32 idx = spare_node_;
        if (idx != kNone) {
            spare_node_ = nodes_[idx].next;
        } else {
            idx = static_cast<u32>(nodes_.size());
            nodes_.emplace_back();
        }
        nodes_[idx] = Node{start, len, prev, next, kAllocated, 0u};
        if (prev != kNone) nodes_[prev].next = idx;
        else first_node_ = idx;
        if (next != kNone) nodes_[next].prev = idx;
        return idx;
    }

    void remove_node(u32 idx) {
        const u32 prev = nodes_[idx].prev;
        const u32 next = nodes_[idx].next;
        if (prev != kNone) nodes_[prev].next = next;
        else first_node_ = next;
        if (next != kNone) nodes_[next].prev = prev;
        nodes_[idx].next = spare_node_;
        spare_node_ = idx;
    }

    // ---- Free lists ----

    void push_free(u32 idx) {
        Node& n = nodes_[idx];
        n.bucket = Policy::bucket_of(n.len);
        n.slot = static_cast<u32>(buckets_[n.bucket].size());
        buckets_[n.bucket].push_back(idx);
        nonempty_[n.bucket / 64u] |= 1ULL << (n.bucket % 64u);
        total_free_ += n.len;
    }

    void remove_free(u32 idx) {
        Node& n = nodes_[idx];
        auto& list = buckets_[n.bucket];
        const u32 last = list.back();
        list[n.slot] = last;
        nodes_[last].slot = n.slot;
        list.pop_back();
        if (list.empty()) nonempty_[n.bucket / 64u] &= ~(1ULL << (n.bucket % 64u));
        n.bucket = kAllocated;
        total_free_ -= n.len;
    }

    u32 first_nonempty(u32 bucket) const {
        for (u32 w = bucket / 64u; w < nonempty_.size(); ++w) {
            u64 mask = nonempty_[w];
            if (w == bucket / 64u) mask &= ~0ULL << (bucket % 64u);
            if (mask) return w * 64u + static_cast<u32>(std::countr_zero(mask));
        }
        return Policy::kNumBuckets;
    }

    // Allocate `need` (prefix included) from a free block; what is left on either side stays free.
    bool try_carve(u32 idx, u64 need, u64 align, u64& out_addr) {
        const u64 blk_start = nodes_[idx].start;
        const u64 blk_end = blk_start + nodes_[idx].len;
        const u64 first = blk_start + Policy::kPrefix;
        const u64 user = std::has_single_bit(align) ? ((first + align - 1u) & ~(align - 1u))
                                                    : ((first + align - 1u) / align) * align;
        const u64 raw = user - Policy::kPrefix;
        if (user < first || raw + need > blk_end) return false;

        remove_free(idx);
        nodes_[idx].start = raw;
        nodes_[idx].len = need;
        if (raw > blk_start) push_free(insert_node(nodes_[idx].prev, idx, blk_start, raw - blk_start));
        if (raw + need < blk_end) push_free(insert_node(idx, nodes_[idx].next, raw + need, blk_end - (raw + need)));
        insert_slot(user, idx);
        out_addr = user;
        return true;
    }

    // ---- User address -> block (open addressing, linear probing, at most half full) ----

    static u32 tag_of(u64 addr) { return static_cast<u32>(addr >> Policy::kKeyShift); }
    std::size_t home(u32 tag) const { return (tag * 0x9E3779B1u) >> table_shift_; }

    std::size_t find_slot(u64 addr) const {
        if (table_.empty()) return kNoSlot;
        const std::size_t mask = table_.size() - 1u;
        const u32 tag = tag_of(addr);
        for (std::size_t i = home(tag); table_[i].node != kNone; i = (i + 1u) & mask) {
            if (table_[i].tag == tag) {
                return (nodes_[table_[i].node].start + Policy::kPrefix == addr) ? i : kNoSlot;
            }
        }
        return kNoSlot;
    }

    void place_slot(Slot s) {
        const std::size_t mask = table_.size() - 1u;
        std::size_t i = home(s.tag);
        while (table_[i].node != kNone) i = (i + 1u) & mask;
        table_[i] = s;
    }

    void insert_slot(u64 addr, u32 idx) {
        if (++num_allocs_ * 2u > table_.size()) {
            std::vector<Slot> old(table_.size() * 2u);
            old.swap(table_);
            --table_shift_;
            for (const Slot& s : old) {
                if (s.node != kNone) place_slot(s);
            }
        }
        place_slot(Slot{tag_of(addr), idx});
    }

    void erase_slot(std::size_t hole) {
        const std::size_t mask = table_.size() - 1u;
        for (std::size_t i = (hole + 1u) & mask; table_[i].node != kNone; i = (i + 1u) & mask) {
            // Pull an entry back only if that does not put it before its home position
            if (((i - home(table_[i].tag)) & mask) >= ((i - hole) & mask)) {
                table_[hole] = table_[i];
                hole = i;
            }
        }
        table_[hole].node = kNone;
        --num_allocs_;
    }

    std::vector<Node> nodes_;
    u32 spare_node_ = kNone;  // unused entries of nodes_, linked through Node::next
    u32 first_node_ = kNone;
    std::array<std::vector<u32>, Policy::kNumBuckets> buckets_;
    std::array<u64, Policy::kNumBuckets / 64u> nonempty_{};  // bit b is set while buckets_[b] has blocks
    u64 total_free_ = 0;
    std::vector<Slot> table_ = std::vector<Slot>(kMinTableSize);
    u32 table_shift_ = 32u - static_cast<u32>(std::countr_zero(kMinTableSize));
    std::size_t num_allocs_ = 0;
};

}  // namespace b2::hle
