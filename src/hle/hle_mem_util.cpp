#include "hle/hle_registry.hpp"

#include "runtime/memory.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace b2::hle {

namespace {

using namespace b2::rt;

// =============================================================================
// nn::mem::StandardAllocator (O(1) TLSF-style segregated free-list + coalescing)
// =============================================================================

struct HostStdAllocator {
    static constexpr u64 kPrefixBytes = 0x40ULL;  // Bayonetta 2's heap wrapper writes metadata at [ptr-0x18..ptr-0x01]!
    static constexpr u32 kNumBuckets = 128u;      // 4 linear sub-buckets per power-of-2 (64B .. 4GiB+)

    struct FreeBlock {
        u64 len = 0;
        u32 bucket = 0;
        u32 slot = 0;
    };

    std::mutex mtx;
    u64 base = 0;
    u64 total_size = 0;
    std::map<u64, FreeBlock> free_by_addr;            // start -> {len, bucket, slot} for O(log F) coalescing
    std::array<std::vector<u64>, kNumBuckets> buckets;
    u64 nonempty_mask[2]{0ULL, 0ULL};                 // bit b set iff !buckets[b].empty()
    std::unordered_map<u64, std::pair<u64, u64>> allocs;  // user_ptr -> {raw_start, raw_len}

    static u32 size_to_bucket(u64 len) {
        if (len < 64ULL) return 0u;
        const u32 msb = 63u - static_cast<u32>(std::countl_zero(len));
        const u32 sub = static_cast<u32>((len >> (msb - 2u)) & 3ULL);
        const u32 b = (msb - 6u) * 4u + sub + 1u;
        return (b < kNumBuckets) ? b : (kNumBuckets - 1u);
    }

    int find_first_nonempty(u32 min_bucket) const {
        if (min_bucket >= kNumBuckets) return -1;
        if (min_bucket < 64u) {
            const u64 m0 = nonempty_mask[0] & (~0ULL << min_bucket);
            if (m0) return static_cast<int>(std::countr_zero(m0));
            if (nonempty_mask[1]) return 64 + static_cast<int>(std::countr_zero(nonempty_mask[1]));
            return -1;
        }
        const u64 m1 = nonempty_mask[1] & (~0ULL << (min_bucket - 64u));
        if (m1) return 64 + static_cast<int>(std::countr_zero(m1));
        return -1;
    }

    void insert_free_locked(u64 start, u64 len) {
        if (len == 0) return;
        const u32 b = size_to_bucket(len);
        auto& vec = buckets[b];
        const u32 slot = static_cast<u32>(vec.size());
        vec.push_back(start);
        nonempty_mask[b >> 6] |= (1ULL << (b & 63u));
        free_by_addr.emplace(start, FreeBlock{len, b, slot});
    }

    void erase_free_locked(std::map<u64, FreeBlock>::iterator it) {
        const u32 b = it->second.bucket;
        const u32 slot = it->second.slot;
        auto& vec = buckets[b];
        const u64 last_addr = vec.back();
        vec.pop_back();
        if (slot < vec.size()) {
            vec[slot] = last_addr;
            auto mit = free_by_addr.find(last_addr);
            if (mit != free_by_addr.end()) mit->second.slot = slot;
        }
        if (vec.empty()) {
            nonempty_mask[b >> 6] &= ~(1ULL << (b & 63u));
        }
        free_by_addr.erase(it);
    }

    void init(u64 addr, u64 sz) {
        std::lock_guard<std::mutex> lk(mtx);
        base = addr;
        total_size = sz;
        free_by_addr.clear();
        for (auto& v : buckets) v.clear();
        nonempty_mask[0] = 0ULL;
        nonempty_mask[1] = 0ULL;
        allocs.clear();
        allocs.reserve(65536);
        if (sz > 0) insert_free_locked(addr, sz);
    }

    u64 try_carve_locked(std::map<u64, FreeBlock>::iterator it, u64 sz, u64 align) {
        const u64 blk_start = it->first;
        const u64 blk_end = blk_start + it->second.len;
        const u64 user_ptr = (blk_start + kPrefixBytes + align - 1ULL) & ~(align - 1ULL);
        if (user_ptr + sz > blk_end) return 0ULL;
        const u64 raw_start = user_ptr - kPrefixBytes;
        const u64 raw_end = user_ptr + sz;
        erase_free_locked(it);
        if (raw_start > blk_start) insert_free_locked(blk_start, raw_start - blk_start);
        if (raw_end < blk_end) insert_free_locked(raw_end, blk_end - raw_end);
        allocs.emplace(user_ptr, std::make_pair(raw_start, raw_end - raw_start));
        return user_ptr;
    }

    u64 alloc(u64 sz, u64 align) {
        std::lock_guard<std::mutex> lk(mtx);
        if (sz == 0) sz = 16;
        if (align < 16) align = 16;
        sz = (sz + 15ULL) & ~15ULL;

        const u64 min_need = sz + kPrefixBytes;
        const u64 worst_need = min_need + (align - 1ULL);
        const u32 b_min = size_to_bucket(min_need);
        const u32 b_worst = size_to_bucket(worst_need);

        // Fast path 1: try up to 4 candidates in the tight-fit bucket to minimize fragmentation
        if (!buckets[b_min].empty()) {
            const auto& vec = buckets[b_min];
            const std::size_t tries = std::min<std::size_t>(vec.size(), 4u);
            for (std::size_t i = 0; i < tries; ++i) {
                const u64 addr = vec[vec.size() - 1u - i];
                auto it = free_by_addr.find(addr);
                if (it != free_by_addr.end()) {
                    if (const u64 ptr = try_carve_locked(it, sz, align)) return ptr;
                }
            }
        }

        // Fast path 2: O(1) guaranteed-fit lookup via single bit-scan (b >= b_worst + 1)
        const int b_guar = find_first_nonempty(b_worst + 1u);
        if (b_guar >= 0) {
            const u64 addr = buckets[static_cast<u32>(b_guar)].back();
            auto it = free_by_addr.find(addr);
            if (it != free_by_addr.end()) {
                if (const u64 ptr = try_carve_locked(it, sz, align)) return ptr;
            }
        }

        // Slow fallback (only when memory is nearly full): scan exact/boundary buckets [b_min..b_worst]
        for (u32 b = b_min; b <= b_worst && b < kNumBuckets; ++b) {
            const auto& vec = buckets[b];
            for (std::size_t i = vec.size(); i > 0; --i) {
                const u64 addr = vec[i - 1u];
                auto it = free_by_addr.find(addr);
                if (it != free_by_addr.end()) {
                    if (const u64 ptr = try_carve_locked(it, sz, align)) return ptr;
                }
            }
        }
        return 0ULL;
    }

    void free_ptr(u64 ptr) {
        if (ptr == 0) return;
        std::lock_guard<std::mutex> lk(mtx);
        auto ait = allocs.find(ptr);
        if (ait == allocs.end()) return;
        u64 start = ait->second.first;
        u64 len = ait->second.second;
        allocs.erase(ait);

        auto next = free_by_addr.lower_bound(start);
        if (next != free_by_addr.end() && start + len == next->first) {
            len += next->second.len;
            auto to_erase = next++;
            erase_free_locked(to_erase);
        }
        if (next != free_by_addr.begin()) {
            auto prev = std::prev(next);
            if (prev->first + prev->second.len == start) {
                start = prev->first;
                len += prev->second.len;
                erase_free_locked(prev);
            }
        }
        insert_free_locked(start, len);
    }

    u64 size_of(u64 ptr) {
        std::lock_guard<std::mutex> lk(mtx);
        auto it = allocs.find(ptr);
        return (it != allocs.end()) ? (it->second.second - kPrefixBytes) : 0ULL;
    }

    u64 max_allocatable() {
        std::lock_guard<std::mutex> lk(mtx);
        u64 best = 0;
        // Highest non-empty bucket contains the largest free block!
        int highest = -1;
        if (nonempty_mask[1]) highest = 64 + (63 - static_cast<int>(std::countl_zero(nonempty_mask[1])));
        else if (nonempty_mask[0]) highest = 63 - static_cast<int>(std::countl_zero(nonempty_mask[0]));
        if (highest >= 0) {
            for (u64 addr : buckets[static_cast<u32>(highest)]) {
                auto it = free_by_addr.find(addr);
                if (it != free_by_addr.end() && it->second.len > kPrefixBytes) {
                    best = std::max(best, it->second.len - kPrefixBytes);
                }
            }
        }
        return best;
    }
};

std::mutex g_alloc_map_mtx;
// Fixed-slot lock-free lookup cache (Bayonetta 2 creates only a handful of StandardAllocators!)
constexpr std::size_t kAllocCacheSlots = 32;
struct AllocCacheEntry {
    std::atomic<u64> va{0};
    std::atomic<HostStdAllocator*> ptr{nullptr};
};
std::array<AllocCacheEntry, kAllocCacheSlots> g_std_alloc_cache;
std::unordered_map<u64, std::unique_ptr<HostStdAllocator>> g_std_allocs;

HostStdAllocator* get_std_alloc(u64 va) {
    for (std::size_t i = 0; i < kAllocCacheSlots; ++i) {
        if (g_std_alloc_cache[i].va.load(std::memory_order_acquire) == va) {
            HostStdAllocator* p = g_std_alloc_cache[i].ptr.load(std::memory_order_acquire);
            if (p) return p;
        }
    }
    std::lock_guard<std::mutex> lk(g_alloc_map_mtx);
    auto& up = g_std_allocs[va];
    if (!up) up = std::make_unique<HostStdAllocator>();
    HostStdAllocator* raw = up.get();
    for (std::size_t i = 0; i < kAllocCacheSlots; ++i) {
        if (g_std_alloc_cache[i].va.load(std::memory_order_relaxed) == 0ULL) {
            g_std_alloc_cache[i].ptr.store(raw, std::memory_order_release);
            g_std_alloc_cache[i].va.store(va, std::memory_order_release);
            break;
        }
    }
    return raw;
}

void hle_stdalloc_ctor(CpuContext& ctx) { (void)get_std_alloc(ctx.x[0]); }
void hle_stdalloc_init(CpuContext& ctx) {
    auto* a = get_std_alloc(ctx.x[0]);
    a->init(ctx.x[1], ctx.x[2]);
    hle_log("nn::mem", "StandardAllocator::Initialize(self=0x%llx, addr=0x%llx, size=0x%llx)",
            static_cast<unsigned long long>(ctx.x[0]),
            static_cast<unsigned long long>(ctx.x[1]),
            static_cast<unsigned long long>(ctx.x[2]));
}
void hle_stdalloc_fini(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_alloc_map_mtx);
    for (std::size_t i = 0; i < kAllocCacheSlots; ++i) {
        if (g_std_alloc_cache[i].va.load(std::memory_order_relaxed) == ctx.x[0]) {
            g_std_alloc_cache[i].va.store(0ULL, std::memory_order_release);
            g_std_alloc_cache[i].ptr.store(nullptr, std::memory_order_release);
        }
    }
    g_std_allocs.erase(ctx.x[0]);
}
void hle_stdalloc_alloc1(CpuContext& ctx) {
    ctx.x[0] = get_std_alloc(ctx.x[0])->alloc(ctx.x[1], 16);
}
void hle_stdalloc_alloc2(CpuContext& ctx) {
    ctx.x[0] = get_std_alloc(ctx.x[0])->alloc(ctx.x[1], ctx.x[2]);
}
void hle_stdalloc_free(CpuContext& ctx) {
    get_std_alloc(ctx.x[0])->free_ptr(ctx.x[1]);
}
void hle_stdalloc_realloc(CpuContext& ctx) {
    auto* a = get_std_alloc(ctx.x[0]);
    const u64 old_ptr = ctx.x[1];
    const u64 new_sz = ctx.x[2];
    if (old_ptr == 0) { ctx.x[0] = a->alloc(new_sz, 16); return; }
    if (new_sz == 0) { a->free_ptr(old_ptr); ctx.x[0] = 0; return; }
    const u64 old_sz = a->size_of(old_ptr);
    const u64 np = a->alloc(new_sz, 16);
    if (np && old_sz) std::memcpy(g_mem_base + np, g_mem_base + old_ptr, static_cast<std::size_t>(std::min(old_sz, new_sz)));
    a->free_ptr(old_ptr);
    ctx.x[0] = np;
}
void hle_stdalloc_sizeof(CpuContext& ctx) { ctx.x[0] = get_std_alloc(ctx.x[0])->size_of(ctx.x[1]); }
void hle_stdalloc_avail(CpuContext& ctx) { ctx.x[0] = get_std_alloc(ctx.x[0])->max_allocatable(); }
void hle_stdalloc_dump(CpuContext&) {}

// =============================================================================
// nn::mem::NumberLineAllocator (O(1) segregated buckets for NVN IDs / sub-allocs)
// =============================================================================

struct HostNumberLine {
    static constexpr u32 kBuckets = 64u;
    struct RangeNode {
        i32 len = 0;
        u32 bucket = 0;
        u32 slot = 0;
    };
    std::mutex mtx;
    std::map<i32, RangeNode> free_ranges;
    std::array<std::vector<i32>, kBuckets> buckets;
    u64 nonempty_mask = 0ULL;
    std::unordered_map<i32, i32> allocs;  // start -> size

    static u32 size_to_bucket(i32 len) {
        if (len <= 1) return 0u;
        const u32 msb = 31u - static_cast<u32>(std::countl_zero(static_cast<u32>(len)));
        const u32 sub = (msb >= 1u) ? ((static_cast<u32>(len) >> (msb - 1u)) & 1u) : 0u;
        const u32 b = msb * 2u + sub;
        return (b < kBuckets) ? b : (kBuckets - 1u);
    }

    void insert_locked(i32 start, i32 len) {
        if (len <= 0) return;
        const u32 b = size_to_bucket(len);
        const u32 slot = static_cast<u32>(buckets[b].size());
        buckets[b].push_back(start);
        nonempty_mask |= (1ULL << b);
        free_ranges.emplace(start, RangeNode{len, b, slot});
    }

    void erase_locked(std::map<i32, RangeNode>::iterator it) {
        const u32 b = it->second.bucket;
        const u32 slot = it->second.slot;
        auto& vec = buckets[b];
        const i32 last = vec.back();
        vec.pop_back();
        if (slot < vec.size()) {
            vec[slot] = last;
            auto mit = free_ranges.find(last);
            if (mit != free_ranges.end()) mit->second.slot = slot;
        }
        if (vec.empty()) nonempty_mask &= ~(1ULL << b);
        free_ranges.erase(it);
    }

    void add_range(i32 start, i32 end) {
        std::lock_guard<std::mutex> lk(mtx);
        if (end > start) insert_locked(start, end - start);
    }

    bool try_carve_locked(std::map<i32, RangeNode>::iterator it, i32* out_addr, i32 sz, i32 align) {
        const i32 s = it->first;
        const i32 e = s + it->second.len;
        const i64 a64 = ((static_cast<i64>(s) + align - 1) / align) * align;
        if (a64 + sz > e) return false;
        const i32 a = static_cast<i32>(a64);
        erase_locked(it);
        if (a > s) insert_locked(s, a - s);
        if (a + sz < e) insert_locked(a + sz, e - (a + sz));
        allocs.emplace(a, sz);
        *out_addr = a;
        return true;
    }

    bool alloc(i32* out_addr, i32 sz, i32 align) {
        std::lock_guard<std::mutex> lk(mtx);
        if (sz <= 0) return false;
        if (align <= 0) align = 1;
        const i64 worst = static_cast<i64>(sz) + static_cast<i64>(align) - 1;
        const u32 b_min = size_to_bucket(sz);
        const u32 b_worst = size_to_bucket(static_cast<i32>(std::min<i64>(worst, 0x7FFFFFFFLL)));

        if (!buckets[b_min].empty()) {
            const auto& vec = buckets[b_min];
            const std::size_t tries = std::min<std::size_t>(vec.size(), 4u);
            for (std::size_t i = 0; i < tries; ++i) {
                auto it = free_ranges.find(vec[vec.size() - 1u - i]);
                if (it != free_ranges.end() && try_carve_locked(it, out_addr, sz, align)) return true;
            }
        }
        if (b_worst + 1u < kBuckets) {
            const u64 m = nonempty_mask & (~0ULL << (b_worst + 1u));
            if (m) {
                const u32 b = static_cast<u32>(std::countr_zero(m));
                auto it = free_ranges.find(buckets[b].back());
                if (it != free_ranges.end() && try_carve_locked(it, out_addr, sz, align)) return true;
            }
        }
        for (u32 b = b_min; b <= b_worst && b < kBuckets; ++b) {
            const auto& vec = buckets[b];
            for (std::size_t i = vec.size(); i > 0; --i) {
                auto it = free_ranges.find(vec[i - 1u]);
                if (it != free_ranges.end() && try_carve_locked(it, out_addr, sz, align)) return true;
            }
        }
        return false;
    }

    void free_id(i32 id) {
        std::lock_guard<std::mutex> lk(mtx);
        auto it = allocs.find(id);
        if (it == allocs.end()) return;
        i32 s = id, len = it->second;
        allocs.erase(it);
        auto next = free_ranges.lower_bound(s);
        if (next != free_ranges.end() && s + len == next->first) {
            len += next->second.len;
            auto to_erase = next++;
            erase_locked(to_erase);
        }
        if (next != free_ranges.begin()) {
            auto prev = std::prev(next);
            if (prev->first + prev->second.len == s) {
                s = prev->first;
                len += prev->second.len;
                erase_locked(prev);
            }
        }
        insert_locked(s, len);
    }
};

struct NlCacheEntry {
    std::atomic<u64> va{0};
    std::atomic<HostNumberLine*> ptr{nullptr};
};
std::array<NlCacheEntry, kAllocCacheSlots> g_nl_cache;
std::unordered_map<u64, std::unique_ptr<HostNumberLine>> g_numlines;

HostNumberLine* get_nl(u64 va) {
    for (std::size_t i = 0; i < kAllocCacheSlots; ++i) {
        if (g_nl_cache[i].va.load(std::memory_order_acquire) == va) {
            HostNumberLine* p = g_nl_cache[i].ptr.load(std::memory_order_acquire);
            if (p) return p;
        }
    }
    std::lock_guard<std::mutex> lk(g_alloc_map_mtx);
    auto& up = g_numlines[va];
    if (!up) up = std::make_unique<HostNumberLine>();
    HostNumberLine* raw = up.get();
    for (std::size_t i = 0; i < kAllocCacheSlots; ++i) {
        if (g_nl_cache[i].va.load(std::memory_order_relaxed) == 0ULL) {
            g_nl_cache[i].ptr.store(raw, std::memory_order_release);
            g_nl_cache[i].va.store(va, std::memory_order_release);
            break;
        }
    }
    return raw;
}

void hle_nl_init(CpuContext& ctx) { (void)get_nl(ctx.x[0]); ctx.x[0] = 0; }
void hle_nl_fini(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_alloc_map_mtx);
    for (std::size_t i = 0; i < kAllocCacheSlots; ++i) {
        if (g_nl_cache[i].va.load(std::memory_order_relaxed) == ctx.x[0]) {
            g_nl_cache[i].va.store(0ULL, std::memory_order_release);
            g_nl_cache[i].ptr.store(nullptr, std::memory_order_release);
        }
    }
    g_numlines.erase(ctx.x[0]);
}
void hle_nl_add_range(CpuContext& ctx) {
    get_nl(ctx.x[0])->add_range(static_cast<i32>(ctx.x[1]), static_cast<i32>(ctx.x[2]));
    ctx.x[0] = 1;
}
void hle_nl_alloc1(CpuContext& ctx) {
    i32 out = 0;
    const bool ok = get_nl(ctx.x[0])->alloc(&out, static_cast<i32>(ctx.x[2]), 1);
    if (ok && ctx.x[1]) mem_write<i32>(ctx.x[1], out);
    ctx.x[0] = ok ? 1 : 0;
}
void hle_nl_alloc2(CpuContext& ctx) {
    i32 out = 0;
    const bool ok = get_nl(ctx.x[0])->alloc(&out, static_cast<i32>(ctx.x[2]), static_cast<i32>(ctx.x[3]));
    if (ok && ctx.x[1]) mem_write<i32>(ctx.x[1], out);
    ctx.x[0] = ok ? 1 : 0;
}
void hle_nl_free(CpuContext& ctx) { get_nl(ctx.x[0])->free_id(static_cast<i32>(ctx.x[1])); }
void hle_nl_sizeof(CpuContext& ctx) {
    auto* nl = get_nl(ctx.x[0]);
    std::lock_guard<std::mutex> lk(nl->mtx);
    auto it = nl->allocs.find(static_cast<i32>(ctx.x[1]));
    ctx.x[0] = (it != nl->allocs.end()) ? static_cast<u64>(it->second) : 0ULL;
}
void hle_nl_total_free(CpuContext& ctx) {
    auto* nl = get_nl(ctx.x[0]);
    std::lock_guard<std::mutex> lk(nl->mtx);
    u64 sum = 0;
    for (const auto& [_, node] : nl->free_ranges) sum += static_cast<u64>(node.len);
    ctx.x[0] = sum;
}
void hle_nl_avail(CpuContext& ctx) {
    auto* nl = get_nl(ctx.x[0]);
    std::lock_guard<std::mutex> lk(nl->mtx);
    u64 best = 0;
    if (nl->nonempty_mask) {
        const u32 hi = 63u - static_cast<u32>(std::countl_zero(nl->nonempty_mask));
        for (i32 addr : nl->buckets[hi]) {
            auto it = nl->free_ranges.find(addr);
            if (it != nl->free_ranges.end()) best = std::max<u64>(best, static_cast<u64>(it->second.len));
        }
    }
    ctx.x[0] = best;
}
void hle_nl_dump(CpuContext&) {}

// =============================================================================
// nn::util (BinaryFileHeader / RelocationTable / SNPrintf / VSNPrintf) & nn::diag
// =============================================================================

void hle_util_refer_symbol(CpuContext&) {}

void hle_bfh_is_valid(CpuContext& ctx) {
    // nn::util::BinaryFileHeader: magic(8), version(4), bom(2), align_shift(1), ...
    const u64 hdr = ctx.x[0];
    const i64 expected_sig = static_cast<i64>(ctx.x[1]);
    const i64 sig = mem_read<i64>(hdr);
    ctx.x[0] = (sig == expected_sig || (sig & 0xFFFFFFFFLL) == (expected_sig & 0xFFFFFFFFLL)) ? 1 : 0;
}
void hle_bfh_is_relocated(CpuContext& ctx) {
    const u16 flags = mem_read<u16>(ctx.x[0] + 0x14);
    ctx.x[0] = (flags & 1u) != 0 ? 1 : 0;
}
void hle_bfh_first_block(CpuContext& ctx) {
    const u16 off = mem_read<u16>(ctx.x[0] + 0x16);
    ctx.x[0] = off ? (ctx.x[0] + off) : 0ULL;
}
void hle_bfh_reloc_table(CpuContext& ctx) {
    const u32 off = mem_read<u32>(ctx.x[0] + 0x18);
    ctx.x[0] = off ? (ctx.x[0] + off) : 0ULL;
}
void hle_bbh_block_size(CpuContext& ctx) {
    ctx.x[0] = mem_read<u32>(ctx.x[0] + 0x08);
}
void hle_reloc_table_relocate(CpuContext& ctx) {
    // Nintendo BNSH / BNTX / BinaryFileHeader RelocationTable format (_RLT)
    const u64 rlt = ctx.x[0];
    if (rlt == 0) return;
    const u32 pos = mem_read<u32>(rlt + 0x04);
    const u32 sec_count = mem_read<u32>(rlt + 0x08);
    const u64 file_base = rlt - pos;
    const u64 sec_base = rlt + 0x10;
    const u64 entry_base = sec_base + static_cast<u64>(sec_count) * 0x18;

    static int s_reloc_log = 0;
    if (++s_reloc_log <= 5) {
        char sig[9]{};
        std::memcpy(sig, g_mem_base + file_base, 8);
        hle_log("nn::util", "RelocationTable::Relocate(file=0x%llx, sig=\"%.8s\", sections=%u, firstBlk=0x%x)",
                static_cast<unsigned long long>(file_base), sig, sec_count,
                static_cast<unsigned>(mem_read<u16>(file_base + 0x16)));
    }

    for (u32 s = 0; s < sec_count; ++s) {
        const u64 sec = sec_base + static_cast<u64>(s) * 0x18;
        u64 base_ptr = mem_read<u64>(sec + 0x00);
        const u32 sec_pos = mem_read<u32>(sec + 0x08);
        const u32 base_entry = mem_read<u32>(sec + 0x10);
        const u32 entry_cnt = mem_read<u32>(sec + 0x14);
        if (base_ptr == 0) base_ptr = file_base + sec_pos;

        for (u32 e = 0; e < entry_cnt; ++e) {
            const u64 ent = entry_base + static_cast<u64>(base_entry + e) * 0x08;
            u64 offset = mem_read<u32>(ent + 0x00);
            const u16 array_cnt = mem_read<u16>(ent + 0x04);
            const u8 ptr_cnt = mem_read<u8>(ent + 0x06);
            const u8 stride = mem_read<u8>(ent + 0x07);
            for (u16 a = 0; a < array_cnt; ++a) {
                for (u8 p = 0; p < ptr_cnt; ++p) {
                    const u64 loc = file_base + offset;
                    const u64 val = mem_read<u64>(loc);
                    if (val != 0) mem_write<u64>(loc, val + base_ptr - sec_pos);
                    offset += 8;
                }
                offset += static_cast<u64>(stride) * 8;
            }
        }
    }
    // Mark file header as relocated (BinaryFileHeader::flag is at +0x14!)
    const u16 flags = mem_read<u16>(file_base + 0x14);
    mem_write<u16>(file_base + 0x14, static_cast<u16>(flags | 1u));
}

void hle_diag_log(CpuContext& ctx) {
    const std::string fmt = read_guest_cstr(ctx.x[1]);
    hle_log("nn::diag", "%s", fmt.c_str());
}
void hle_diag_abort(CpuContext& ctx) {
    const std::string cond = read_guest_cstr(ctx.x[0]);
    const std::string func = read_guest_cstr(ctx.x[1]);
    const std::string file = read_guest_cstr(ctx.x[2]);
    hle_log("nn::diag:ABORT", "cond=\"%s\" func=\"%s\" file=\"%s\" line=%d",
            cond.c_str(), func.c_str(), file.c_str(), static_cast<int>(ctx.x[3]));
    std::exit(102);
}
void hle_diag_assert(CpuContext& ctx) {
    const std::string cond = read_guest_cstr(ctx.x[1]);
    const std::string func = read_guest_cstr(ctx.x[2]);
    const std::string file = read_guest_cstr(ctx.x[3]);
    hle_log("nn::diag:ASSERT", "cond=\"%s\" func=\"%s\" file=\"%s\" line=%d",
            cond.c_str(), func.c_str(), file.c_str(), static_cast<int>(ctx.x[4]));
    std::exit(103);
}
void hle_unexpected_default(CpuContext& ctx) {
    hle_log("nn::detail", "UnexpectedDefaultImpl at %s:%d", read_guest_cstr(ctx.x[1]).c_str(), static_cast<int>(ctx.x[2]));
    std::exit(104);
}
void hle_result_is_success(CpuContext& ctx) { ctx.x[0] = (static_cast<u32>(ctx.x[0]) == 0) ? 1 : 0; }
void hle_result_is_failure(CpuContext& ctx) { ctx.x[0] = (static_cast<u32>(ctx.x[0]) != 0) ? 1 : 0; }
void hle_result_get_module(CpuContext& ctx) { ctx.x[0] = static_cast<u32>(ctx.x[0]) & 0x1FFu; }
void hle_result_get_desc(CpuContext& ctx) { ctx.x[0] = (static_cast<u32>(ctx.x[0]) >> 9) & 0x1FFFu; }

// Minimal crypto stubs (used by NEX/Pia online; clean no-ops for offline boot)
void hle_crypto_noop(CpuContext&) {}

}  // namespace

void register_all_mem_util() {
    register_import("_ZN2nn3mem17StandardAllocatorC1Ev", &hle_stdalloc_ctor);
    register_import("_ZN2nn3mem17StandardAllocator10InitializeEPvm", &hle_stdalloc_init);
    register_import("_ZN2nn3mem17StandardAllocator10InitializeEPvmb", &hle_stdalloc_init);
    register_import("_ZN2nn3mem17StandardAllocator8FinalizeEv", &hle_stdalloc_fini);
    register_import("_ZN2nn3mem17StandardAllocator8AllocateEm", &hle_stdalloc_alloc1);
    register_import("_ZN2nn3mem17StandardAllocator8AllocateEmm", &hle_stdalloc_alloc2);
    register_import("_ZN2nn3mem17StandardAllocator4FreeEPv", &hle_stdalloc_free);
    register_import("_ZN2nn3mem17StandardAllocator10ReallocateEPvm", &hle_stdalloc_realloc);
    register_import("_ZNK2nn3mem17StandardAllocator9GetSizeOfEPKv", &hle_stdalloc_sizeof);
    register_import("_ZNK2nn3mem17StandardAllocator18GetAllocatableSizeEv", &hle_stdalloc_avail);
    register_import("_ZNK2nn3mem17StandardAllocator4DumpEv", &hle_stdalloc_dump);

    register_import("_ZN2nn3mem19NumberLineAllocator10InitializeEPFPvmS2_ES2_PFvS2_S2_ES2_b", &hle_nl_init);
    register_import("_ZN2nn3mem19NumberLineAllocator8FinalizeEv", &hle_nl_fini);
    register_import("_ZN2nn3mem19NumberLineAllocator8AddRangeEii", &hle_nl_add_range);
    register_import("_ZN2nn3mem19NumberLineAllocator8AllocateEPii", &hle_nl_alloc1);
    register_import("_ZN2nn3mem19NumberLineAllocator8AllocateEPiii", &hle_nl_alloc2);
    register_import("_ZN2nn3mem19NumberLineAllocator4FreeEi", &hle_nl_free);
    register_import("_ZN2nn3mem19NumberLineAllocator9GetSizeOfEi", &hle_nl_sizeof);
    register_import("_ZN2nn3mem19NumberLineAllocator16GetTotalFreeSizeEv", &hle_nl_total_free);
    register_import("_ZN2nn3mem19NumberLineAllocator18GetAllocatableSizeEv", &hle_nl_avail);
    register_import("_ZN2nn3mem19NumberLineAllocator4DumpEmi", &hle_nl_dump);

    // Delegate nn::util::SNPrintf / VSNPrintf to snprintf / vsnprintf registered in hle_libc
    if (auto fn = find_import("snprintf")) register_import("_ZN2nn4util8SNPrintfEPcmPKcz", fn);
    if (auto fn = find_import("vsnprintf")) register_import("_ZN2nn4util9VSNPrintfEPcmPKcSt9__va_list", fn);
    register_import("_ZN2nn4util11ReferSymbolEPKv", &hle_util_refer_symbol);
    register_import("_ZNK2nn4util16BinaryFileHeader7IsValidEliii", &hle_bfh_is_valid);
    register_import("_ZNK2nn4util16BinaryFileHeader11IsRelocatedEv", &hle_bfh_is_relocated);
    register_import("_ZN2nn4util16BinaryFileHeader13GetFirstBlockEv", &hle_bfh_first_block);
    register_import("_ZNK2nn4util16BinaryFileHeader13GetFirstBlockEv", &hle_bfh_first_block);
    register_import("_ZN2nn4util16BinaryFileHeader18GetRelocationTableEv", &hle_bfh_reloc_table);
    register_import("_ZNK2nn4util17BinaryBlockHeader12GetBlockSizeEv", &hle_bbh_block_size);
    register_import("_ZN2nn4util15RelocationTable8RelocateEv", &hle_reloc_table_relocate);

    register_import("_ZN2nn4diag6detail7LogImplERKNS0_11LogMetaDataEPKcz", &hle_diag_log);
    register_import("_ZN2nn4diag6detail9AbortImplEPKcS3_S3_i", &hle_diag_abort);
    register_import("_ZN2nn4diag6detail9AbortImplEPKcS3_S3_iPKNS_6ResultES3_z", &hle_diag_abort);
    register_import("nndetailDiagAbortFormatImpl", &hle_diag_abort);
    register_import("_ZN2nn4diag6detail18OnAssertionFailureENS0_13AssertionTypeEPKcS4_S4_i", &hle_diag_assert);
    register_import("_ZN2nn6detail21UnexpectedDefaultImplEPKcS2_i", &hle_unexpected_default);
    register_import("nnResultIsSuccess", &hle_result_is_success);
    register_import("nnResultIsFailure", &hle_result_is_failure);
    register_import("nnResultGetModule", &hle_result_get_module);
    register_import("nnResultGetDescription", &hle_result_get_desc);

    register_import("_ZN2nn6crypto16GenerateSha1HashEPvmPKvm", &hle_crypto_noop);
    register_import("_ZN2nn6crypto6detail7Md5Impl10InitializeEv", &hle_crypto_noop);
    register_import("_ZN2nn6crypto6detail7Md5Impl6UpdateEPKvm", &hle_crypto_noop);
    register_import("_ZN2nn6crypto6detail7Md5Impl7GetHashEPvm", &hle_crypto_noop);
    register_import("_ZN2nn6crypto6detail8Sha1Impl10InitializeEv", &hle_crypto_noop);
    register_import("_ZN2nn6crypto6detail8Sha1Impl6UpdateEPKvm", &hle_crypto_noop);
    register_import("_ZN2nn6crypto6detail8Sha1Impl7GetHashEPvm", &hle_crypto_noop);
    register_import("_ZN2nn6crypto6detail7AesImplILm16EE10InitializeEPKvmb", &hle_crypto_noop);
    register_import("_ZNK2nn6crypto6detail7AesImplILm16EE12DecryptBlockEPvmPKvm", &hle_crypto_noop);
    register_import("_ZNK2nn6crypto6detail7AesImplILm16EE12EncryptBlockEPvmPKvm", &hle_crypto_noop);
}

}  // namespace b2::hle
