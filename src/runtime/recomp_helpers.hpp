#pragma once

#include "runtime/button_signs.hpp"
#include "runtime/cheats.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/dispatch.hpp"
#include "runtime/game_options.hpp"
#include "runtime/memory.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <type_traits>

namespace b2::rt {

// =============================================================================
// Condition Evaluation & Flag Arithmetic (ARMv8.0-A)
// =============================================================================

inline bool cond_eval(u8 cond, bool n, bool z, bool c, bool v) {
    switch (cond & 0xFu) {
        case 0x0: return z;                  // EQ
        case 0x1: return !z;                 // NE
        case 0x2: return c;                  // CS / HS
        case 0x3: return !c;                 // CC / LO
        case 0x4: return n;                  // MI
        case 0x5: return !n;                 // PL
        case 0x6: return v;                  // VS
        case 0x7: return !v;                 // VC
        case 0x8: return c && !z;            // HI
        case 0x9: return !c || z;            // LS
        case 0xA: return n == v;             // GE
        case 0xB: return n != v;             // LT
        case 0xC: return !z && (n == v);     // GT
        case 0xD: return z || (n != v);      // LE
        case 0xE: return true;               // AL
        case 0xF: return true;               // NV
    }
    return false;
}

inline u32 adds32(u32 a, u32 b, bool& n, bool& z, bool& c, bool& v) {
    const u32 r = a + b;
    n = (r >> 31) != 0;
    z = (r == 0);
    c = (r < a);
    v = (((~(a ^ b)) & (a ^ r)) >> 31) != 0;
    return r;
}

inline u64 adds64(u64 a, u64 b, bool& n, bool& z, bool& c, bool& v) {
    const u64 r = a + b;
    n = (r >> 63) != 0;
    z = (r == 0);
    c = (r < a);
    v = (((~(a ^ b)) & (a ^ r)) >> 63) != 0;
    return r;
}

inline u32 subs32(u32 a, u32 b, bool& n, bool& z, bool& c, bool& v) {
    const u32 r = a - b;
    n = (r >> 31) != 0;
    z = (r == 0);
    c = (a >= b);  // ARMv8 inverted borrow
    v = (((a ^ b) & (a ^ r)) >> 31) != 0;
    return r;
}

inline u64 subs64(u64 a, u64 b, bool& n, bool& z, bool& c, bool& v) {
    const u64 r = a - b;
    n = (r >> 63) != 0;
    z = (r == 0);
    c = (a >= b);  // ARMv8 inverted borrow
    v = (((a ^ b) & (a ^ r)) >> 63) != 0;
    return r;
}

inline u32 adcs32(u32 a, u32 b, bool cin, bool& n, bool& z, bool& c, bool& v) {
    const u64 sum = static_cast<u64>(a) + static_cast<u64>(b) + (cin ? 1u : 0u);
    const u32 r = static_cast<u32>(sum);
    n = (r >> 31) != 0;
    z = (r == 0);
    c = (sum >> 32) != 0;
    v = (((~(a ^ b)) & (a ^ r)) >> 31) != 0;
    return r;
}

inline u64 adcs64(u64 a, u64 b, bool cin, bool& n, bool& z, bool& c, bool& v) {
    const unsigned __int128 sum = static_cast<unsigned __int128>(a) +
                                  static_cast<unsigned __int128>(b) + (cin ? 1u : 0u);
    const u64 r = static_cast<u64>(sum);
    n = (r >> 63) != 0;
    z = (r == 0);
    c = (sum >> 64) != 0;
    v = (((~(a ^ b)) & (a ^ r)) >> 63) != 0;
    return r;
}

inline u32 sbcs32(u32 a, u32 b, bool cin, bool& n, bool& z, bool& c, bool& v) {
    return adcs32(a, ~b, cin, n, z, c, v);
}

inline u64 sbcs64(u64 a, u64 b, bool cin, bool& n, bool& z, bool& c, bool& v) {
    return adcs64(a, ~b, cin, n, z, c, v);
}

inline u32 set_nz32(u32 r, bool& n, bool& z, bool& c, bool& v) {
    n = (r >> 31) != 0;
    z = (r == 0);
    c = false;
    v = false;
    return r;
}

inline u64 set_nz64(u64 r, bool& n, bool& z, bool& c, bool& v) {
    n = (r >> 63) != 0;
    z = (r == 0);
    c = false;
    v = false;
    return r;
}

inline void ccmp32(u32 a, u32 b, u8 nzcv, u8 cond, bool is_cmn, bool& n, bool& z, bool& c, bool& v) {
    if (cond_eval(cond, n, z, c, v)) {
        if (is_cmn) (void)adds32(a, b, n, z, c, v);
        else (void)subs32(a, b, n, z, c, v);
    } else {
        n = (nzcv & 8u) != 0;
        z = (nzcv & 4u) != 0;
        c = (nzcv & 2u) != 0;
        v = (nzcv & 1u) != 0;
    }
}

inline void ccmp64(u64 a, u64 b, u8 nzcv, u8 cond, bool is_cmn, bool& n, bool& z, bool& c, bool& v) {
    if (cond_eval(cond, n, z, c, v)) {
        if (is_cmn) (void)adds64(a, b, n, z, c, v);
        else (void)subs64(a, b, n, z, c, v);
    } else {
        n = (nzcv & 8u) != 0;
        z = (nzcv & 4u) != 0;
        c = (nzcv & 2u) != 0;
        v = (nzcv & 1u) != 0;
    }
}

// =============================================================================
// Shifts, Extends, Bitfields, Multiply/Divide, Bit Ops
// =============================================================================

inline u32 shift32(u32 v, u8 stype, u8 amt) {
    amt &= 31u;
    if (amt == 0) return v;
    switch (stype) {
        case 0: return v << amt;
        case 1: return v >> amt;
        case 2: return static_cast<u32>(static_cast<i32>(v) >> amt);
        case 3: return std::rotr(v, static_cast<int>(amt));
    }
    return v;
}

inline u64 shift64(u64 v, u8 stype, u8 amt) {
    amt &= 63u;
    if (amt == 0) return v;
    switch (stype) {
        case 0: return v << amt;
        case 1: return v >> amt;
        case 2: return static_cast<u64>(static_cast<i64>(v) >> amt);
        case 3: return std::rotr(v, static_cast<int>(amt));
    }
    return v;
}

inline u64 extend_val(u64 v, u8 ext_type, u8 shift) {
    u64 e = v;
    switch (ext_type) {
        case 0: e = static_cast<u64>(static_cast<u8>(v)); break;
        case 1: e = static_cast<u64>(static_cast<u16>(v)); break;
        case 2: e = static_cast<u64>(static_cast<u32>(v)); break;
        case 3: e = v; break;
        case 4: e = static_cast<u64>(static_cast<i64>(static_cast<i8>(v))); break;
        case 5: e = static_cast<u64>(static_cast<i64>(static_cast<i16>(v))); break;
        case 6: e = static_cast<u64>(static_cast<i64>(static_cast<i32>(v))); break;
        case 7: e = v; break;
    }
    return shift ? (e << shift) : e;
}

inline u32 ubfm32(u32 src, u8 immr, u32 wmask, u32 tmask) {
    return (std::rotr(src, static_cast<int>(immr & 31u)) & wmask) & tmask;
}

inline u64 ubfm64(u64 src, u8 immr, u64 wmask, u64 tmask) {
    return (std::rotr(src, static_cast<int>(immr & 63u)) & wmask) & tmask;
}

inline u32 sbfm32(u32 src, u8 immr, u8 imms, u32 wmask, u32 tmask) {
    const u32 bot = std::rotr(src, static_cast<int>(immr & 31u)) & wmask;
    const u32 top = ((src >> (imms & 31u)) & 1u) ? ~0u : 0u;
    return (top & ~tmask) | (bot & tmask);
}

inline u64 sbfm64(u64 src, u8 immr, u8 imms, u64 wmask, u64 tmask) {
    const u64 bot = std::rotr(src, static_cast<int>(immr & 63u)) & wmask;
    const u64 top = ((src >> (imms & 63u)) & 1ULL) ? ~0ULL : 0ULL;
    return (top & ~tmask) | (bot & tmask);
}

inline u32 bfm32(u32 dst, u32 src, u8 immr, u32 wmask, u32 tmask) {
    const u32 bot = (dst & ~wmask) | (std::rotr(src, static_cast<int>(immr & 31u)) & wmask);
    return (dst & ~tmask) | (bot & tmask);
}

inline u64 bfm64(u64 dst, u64 src, u8 immr, u64 wmask, u64 tmask) {
    const u64 bot = (dst & ~wmask) | (std::rotr(src, static_cast<int>(immr & 63u)) & wmask);
    return (dst & ~tmask) | (bot & tmask);
}

inline u32 extr32(u32 rn, u32 rm, u8 lsb) {
    lsb &= 31u;
    if (lsb == 0) return rm;
    const u64 combined = (static_cast<u64>(rn) << 32) | static_cast<u64>(rm);
    return static_cast<u32>(combined >> lsb);
}

inline u64 extr64(u64 rn, u64 rm, u8 lsb) {
    lsb &= 63u;
    if (lsb == 0) return rm;
    return (rn << (64u - lsb)) | (rm >> lsb);
}

inline u32 udiv32(u32 a, u32 b) { return b == 0 ? 0u : (a / b); }
inline u64 udiv64(u64 a, u64 b) { return b == 0 ? 0ULL : (a / b); }

inline u32 sdiv32(u32 ua, u32 ub) {
    const i32 a = static_cast<i32>(ua);
    const i32 b = static_cast<i32>(ub);
    if (b == 0) return 0u;
    if (a == std::numeric_limits<i32>::min() && b == -1) return static_cast<u32>(a);
    return static_cast<u32>(a / b);
}

inline u64 sdiv64(u64 ua, u64 ub) {
    const i64 a = static_cast<i64>(ua);
    const i64 b = static_cast<i64>(ub);
    if (b == 0) return 0ULL;
    if (a == std::numeric_limits<i64>::min() && b == -1) return static_cast<u64>(a);
    return static_cast<u64>(a / b);
}

inline u64 smulh64(u64 a, u64 b) {
    const __int128 prod = static_cast<__int128>(static_cast<i64>(a)) *
                          static_cast<__int128>(static_cast<i64>(b));
    return static_cast<u64>(static_cast<unsigned __int128>(prod) >> 64);
}

inline u64 umulh64(u64 a, u64 b) {
    const unsigned __int128 prod = static_cast<unsigned __int128>(a) *
                                   static_cast<unsigned __int128>(b);
    return static_cast<u64>(prod >> 64);
}

inline u32 rbit32(u32 v) {
    v = ((v >> 1) & 0x55555555u) | ((v & 0x55555555u) << 1);
    v = ((v >> 2) & 0x33333333u) | ((v & 0x33333333u) << 2);
    v = ((v >> 4) & 0x0F0F0F0Fu) | ((v & 0x0F0F0F0Fu) << 4);
    v = ((v >> 8) & 0x00FF00FFu) | ((v & 0x00FF00FFu) << 8);
    return (v >> 16) | (v << 16);
}

inline u64 rbit64(u64 v) {
    return (static_cast<u64>(rbit32(static_cast<u32>(v))) << 32) |
           static_cast<u64>(rbit32(static_cast<u32>(v >> 32)));
}

inline u32 rev16_32(u32 v) {
    return ((v & 0x00FF00FFu) << 8) | ((v & 0xFF00FF00u) >> 8);
}

inline u64 rev16_64(u64 v) {
    return ((v & 0x00FF00FF00FF00FFULL) << 8) | ((v & 0xFF00FF00FF00FF00ULL) >> 8);
}

inline u32 rev32_32(u32 v) { return __builtin_bswap32(v); }
inline u64 rev32_64(u64 v) {
    return (static_cast<u64>(__builtin_bswap32(static_cast<u32>(v >> 32))) << 32) |
           static_cast<u64>(__builtin_bswap32(static_cast<u32>(v)));
}
inline u64 rev64(u64 v) { return __builtin_bswap64(v); }

inline u32 clz32(u32 v) { return static_cast<u32>(std::countl_zero(v)); }
inline u64 clz64(u64 v) { return static_cast<u64>(std::countl_zero(v)); }
inline u32 cls32(u32 v) {
    const u32 sign_ext = static_cast<u32>(static_cast<i32>(v) >> 31);
    return static_cast<u32>(std::countl_zero((v ^ sign_ext) << 1));
}
inline u64 cls64(u64 v) {
    const u64 sign_ext = static_cast<u64>(static_cast<i64>(v) >> 63);
    return static_cast<u64>(std::countl_zero((v ^ sign_ext) << 1));
}

// =============================================================================
// Atomic / Ordered & LL/SC Exclusives (ARMv8.0-A)
// =============================================================================

// LDAR/LDAXR and STLR/STLXR are RCsc on ARM: a load-acquire never passes an earlier store-release, not even to
// another address. C++ acquire/release allows that, and so does x86 for a plain store, so both sides use seq_cst
// (loads stay a plain MOV on x86; stores become XCHG).

template <typename T>
inline T atomic_ldar(u64 addr) {
    std::atomic_ref<T> ref(*reinterpret_cast<T*>(g_mem_base + addr));
    return ref.load(std::memory_order_seq_cst);
}

template <typename T>
inline void atomic_stlr(u64 addr, T val) {
    std::atomic_ref<T> ref(*reinterpret_cast<T*>(g_mem_base + addr));
    ref.store(val, std::memory_order_seq_cst);
}

template <typename T>
inline T atomic_ldxr(CpuContext& ctx, u64 addr, bool acquire) {
    std::atomic_ref<T> ref(*reinterpret_cast<T*>(g_mem_base + addr));
    const T val = ref.load(acquire ? std::memory_order_seq_cst : std::memory_order_relaxed);
    ctx.excl_addr = addr;
    ctx.excl_val_lo = static_cast<u64>(val);
    ctx.excl_size = static_cast<u8>(sizeof(T));
    return val;
}

template <typename T>
inline u32 atomic_stxr(CpuContext& ctx, u64 addr, T val, bool release) {
    if (ctx.excl_size != sizeof(T) || ctx.excl_addr != addr) {
        ctx.excl_size = 0;
        return 1u;
    }
    T expected = static_cast<T>(ctx.excl_val_lo);
    std::atomic_ref<T> ref(*reinterpret_cast<T*>(g_mem_base + addr));
    const bool ok = ref.compare_exchange_strong(
        expected, val,
        release ? std::memory_order_seq_cst : std::memory_order_relaxed,
        std::memory_order_relaxed);
    ctx.excl_size = 0;
    return ok ? 0u : 1u;
}

// Two halves that do not belong together are found by atomic_stxp, which then fails: ARM promises no more than that either.
inline void atomic_ldxp(CpuContext& ctx, u64 addr, bool sf64, u64& out_lo, u64& out_hi) {
    if (sf64) {
        out_lo = atomic_ldar<u64>(addr);
        out_hi = atomic_ldar<u64>(addr + 8);
    } else {
        const u64 both = atomic_ldar<u64>(addr);
        out_lo = static_cast<u32>(both);
        out_hi = both >> 32;
    }
    ctx.excl_addr = addr;
    ctx.excl_val_lo = out_lo;
    ctx.excl_val_hi = out_hi;
    ctx.excl_size = sf64 ? 16 : 8;
}

// `addr` is a multiple of 16, as on ARM. Every processor that runs a 64-bit Windows of today has this instruction (cmpxchg16b), but
// the code around this function is built without it. Inside that code, some versions of the compiler would call a library instead.
__attribute__((noinline, target("cx16"))) inline bool exchange_pair(u64 addr, u64 lo, u64 hi, u64 new_lo, u64 new_hi) {
    const auto both = [](u64 l, u64 h) { return static_cast<unsigned __int128>(h) << 64 | l; };
    return __sync_bool_compare_and_swap(reinterpret_cast<unsigned __int128*>(g_mem_base + addr), both(lo, hi), both(new_lo, new_hi));
}

// One exchange of the whole pair: the game also writes half of it with atomic_stxr, in the lists of its free objects, and a
// lock that only pairs know would lose what was given back in between.
inline u32 atomic_stxp(CpuContext& ctx, u64 addr, bool sf64, u64 val_lo, u64 val_hi) {
    const bool held = ctx.excl_size == (sf64 ? 16 : 8) && ctx.excl_addr == addr;
    ctx.excl_size = 0;
    if (!held) return 1u;
    if (sf64) return exchange_pair(addr, ctx.excl_val_lo, ctx.excl_val_hi, val_lo, val_hi) ? 0u : 1u;
    const auto both = [](u64 lo, u64 hi) { return hi << 32 | static_cast<u32>(lo); };
    u64 expected = both(ctx.excl_val_lo, ctx.excl_val_hi);
    std::atomic_ref<u64> ref(*reinterpret_cast<u64*>(g_mem_base + addr));
    return ref.compare_exchange_strong(expected, both(val_lo, val_hi)) ? 0u : 1u;
}

// =============================================================================
// Scalar Floating-Point Helpers (Exact ARMv8 Semantics)
// =============================================================================

template <typename F>
inline void fcmp(F a, F b, bool& n, bool& z, bool& c, bool& v) {
    if (std::isnan(a) || std::isnan(b)) {
        n = false; z = false; c = true; v = true;
    } else if (a == b) {
        n = false; z = true; c = true; v = false;
    } else if (a < b) {
        n = true; z = false; c = false; v = false;
    } else {
        n = false; z = false; c = true; v = false;
    }
}

template <typename F>
inline void fccmp(F a, F b, u8 nzcv, u8 cond, bool& n, bool& z, bool& c, bool& v) {
    if (cond_eval(cond, n, z, c, v)) {
        fcmp(a, b, n, z, c, v);
    } else {
        n = (nzcv & 8u) != 0;
        z = (nzcv & 4u) != 0;
        c = (nzcv & 2u) != 0;
        v = (nzcv & 1u) != 0;
    }
}

template <typename F>
inline F fmax_arm(F a, F b) {
    if (std::isnan(a)) return a;
    if (std::isnan(b)) return b;
    if (a == F(0) && b == F(0)) return std::signbit(a) ? b : a;
    return (a > b) ? a : b;
}

template <typename F>
inline F fmin_arm(F a, F b) {
    if (std::isnan(a)) return a;
    if (std::isnan(b)) return b;
    if (a == F(0) && b == F(0)) return std::signbit(a) ? a : b;
    return (a < b) ? a : b;
}

template <typename F>
inline F fmaxnm_arm(F a, F b) { return std::fmax(a, b); }

template <typename F>
inline F fminnm_arm(F a, F b) { return std::fmin(a, b); }

// FRECPE / FRSQRTE return the 8-bit table estimates the architecture defines (ARM ARM: FPRecipEstimate,
// FPRSqrtEstimate). Game code refines them with FRECPS / FRSQRTS, so the exact start value matters.
// Input bit 8 (FRECPE) or bits 8:7 (FRSQRTE) hold the implicit leading one; the result's low 8 bits are the fraction.
inline constexpr std::array<u8, 512> kRecipEstimate = [] {
    std::array<u8, 512> t{};
    for (u32 i = 256; i < 512; ++i) t[i] = static_cast<u8>(((1u << 19) / (i * 2 + 1) + 1) / 2);
    return t;
}();
inline constexpr std::array<u8, 512> kRecipSqrtEstimate = [] {
    std::array<u8, 512> t{};
    for (u32 i = 128; i < 512; ++i) {
        const u32 a = i < 256 ? i * 2 + 1 : ((i & ~1u) + 1) * 2;
        u32 b = 512;
        while (a * (b + 1) * (b + 1) < (1u << 28)) ++b;
        t[i] = static_cast<u8>((b + 1) / 2);
    }
    return t;
}();

template <typename F>
struct FpLayout {
    using Bits = std::conditional_t<sizeof(F) == 4, u32, u64>;
    static constexpr int kFracBits = std::numeric_limits<F>::digits - 1;
    static constexpr int kBias = std::numeric_limits<F>::max_exponent - 1;
    static constexpr Bits kSign = Bits(1) << (sizeof(F) * 8 - 1);
    // Fraction left-aligned to 52 bits, as in the ARM pseudocode.
    static u64 frac52(Bits raw) { return (u64(raw) << (52 - kFracBits)) & ((1ULL << 52) - 1); }
    static int exponent(Bits raw) { return static_cast<int>((raw & ~kSign) >> kFracBits); }
    static F make(Bits sign, int exp, u64 frac) {
        return std::bit_cast<F>(static_cast<Bits>(sign | (Bits(exp) << kFracBits) | Bits(frac >> (52 - kFracBits))));
    }
};

template <typename F>
inline F frecpe_arm(F v) {
    using L = FpLayout<F>;
    if (std::isnan(v)) return v + v;
    if (std::isinf(v)) return std::copysign(F(0), v);
    const auto raw = std::bit_cast<typename L::Bits>(v);
    int exp = L::exponent(raw);
    u64 frac = L::frac52(raw);
    if (exp == 0) {
        if ((frac >> 50) == 0) return std::copysign(std::numeric_limits<F>::infinity(), v);  // Zero, or 1/v overflows
        const int shift = (frac >> 51) ? 1 : 2;
        exp = 1 - shift;
        frac = (frac << shift) & ((1ULL << 52) - 1);
    }
    int rexp = 2 * L::kBias - 1 - exp;
    u64 rfrac = u64(kRecipEstimate[256u | u32(frac >> 44)]) << 44;
    if (rexp <= 0) {  // Subnormal result
        rfrac = ((1ULL << 52) | rfrac) >> (1 - rexp);
        rexp = 0;
    }
    return L::make(raw & L::kSign, rexp, rfrac);
}

template <typename F>
inline F frsqrte_arm(F v) {
    using L = FpLayout<F>;
    if (std::isnan(v)) return v + v;
    if (v == F(0)) return std::copysign(std::numeric_limits<F>::infinity(), v);
    if (std::signbit(v)) return std::numeric_limits<F>::quiet_NaN();
    if (std::isinf(v)) return F(0);
    const auto raw = std::bit_cast<typename L::Bits>(v);
    int exp = L::exponent(raw);
    u64 frac = L::frac52(raw);
    if (exp == 0) {
        const int shift = std::countl_zero(frac) - 11;
        exp = 1 - shift;
        frac = (frac << shift) & ((1ULL << 52) - 1);
    }
    const u32 idx = (exp & 1) ? (128u | u32(frac >> 45)) : (256u | u32(frac >> 44));
    return L::make(0, (3 * L::kBias - 1 - exp) / 2, u64(kRecipSqrtEstimate[idx]) << 44);
}

// Newton-Raphson steps: fused, and infinity * 0 counts as 0 so that an infinite estimate stays infinite.
template <typename F>
inline F frecps_arm(F a, F b) {
    if ((std::isinf(a) && b == F(0)) || (a == F(0) && std::isinf(b))) return F(2);
    return std::fma(-a, b, F(2));
}
template <typename F>
inline F frsqrts_arm(F a, F b) {
    if ((std::isinf(a) && b == F(0)) || (a == F(0) && std::isinf(b))) return F(1.5);
    return std::fma(-a, b, F(3)) * F(0.5);
}

// Rounding modes: 0=toward zero (Z), 1=minus inf (M), 2=plus inf (P), 3=nearest even (N), 4=nearest away (A)
inline double apply_fround(double x, u8 rmode) {
    switch (rmode) {
        case 0: return std::trunc(x);
        case 1: return std::floor(x);
        case 2: return std::ceil(x);
        case 3: return std::rint(x);
        case 4: return std::round(x);
    }
    return std::trunc(x);
}

inline i32 fcvt_to_i32(double x, u8 rmode) {
    if (std::isnan(x)) return 0;
    const double r = apply_fround(x, rmode);
    if (r >= 2147483648.0) return std::numeric_limits<i32>::max();
    if (r <= -2147483648.0) return std::numeric_limits<i32>::min();
    return static_cast<i32>(r);
}

inline u32 fcvt_to_u32(double x, u8 rmode) {
    if (std::isnan(x)) return 0;
    const double r = apply_fround(x, rmode);
    if (r <= 0.0) return 0u;
    if (r >= 4294967296.0) return std::numeric_limits<u32>::max();
    return static_cast<u32>(r);
}

inline i64 fcvt_to_i64(double x, u8 rmode) {
    if (std::isnan(x)) return 0;
    const double r = apply_fround(x, rmode);
    if (r >= 9223372036854775808.0) return std::numeric_limits<i64>::max();
    if (r <= -9223372036854775808.0) return std::numeric_limits<i64>::min();
    return static_cast<i64>(r);
}

inline u64 fcvt_to_u64(double x, u8 rmode) {
    if (std::isnan(x)) return 0;
    const double r = apply_fround(x, rmode);
    if (r <= 0.0) return 0ULL;
    if (r >= 18446744073709551616.0) return std::numeric_limits<u64>::max();
    return static_cast<u64>(r);
}

// =============================================================================
// NEON / Advanced SIMD Helpers (Exact ARMv8.0-A Lane Semantics)
// =============================================================================

inline Vec128 simd_movi(u64 pat64, bool q, bool invert) {
    Vec128 r{};
    const u64 p = invert ? ~pat64 : pat64;
    r.set_u64(0, p);
    r.set_u64(1, q ? p : 0ULL);
    return r;
}

inline Vec128 simd_bitop(const Vec128& a, const Vec128& b, const Vec128& dst, bool q, u8 mode) {
    // mode: 0=AND, 1=BIC, 2=ORR, 3=ORN, 4=EOR, 5=BSL, 6=BIT, 7=BIF
    Vec128 r{};
    const unsigned n = q ? 2u : 1u;
    for (unsigned i = 0; i < n; ++i) {
        const u64 x = a.u64_at(i);
        const u64 y = b.u64_at(i);
        const u64 d = dst.u64_at(i);
        u64 o = 0;
        switch (mode) {
            case 0: o = x & y; break;
            case 1: o = x & ~y; break;
            case 2: o = x | y; break;
            case 3: o = x | ~y; break;
            case 4: o = x ^ y; break;
            case 5: o = (d & x) | (~d & y); break;  // BSL: dst selects rn vs rm
            case 6: o = (y & x) | (~y & d); break;  // BIT: rm selects rn vs dst
            case 7: o = (~y & x) | (y & d); break;  // BIF: ~rm selects rn vs dst
        }
        r.set_u64(i, o);
    }
    return r;
}

inline Vec128 simd_not(const Vec128& a, bool q) {
    Vec128 r{};
    r.set_u64(0, ~a.u64_at(0));
    if (q) r.set_u64(1, ~a.u64_at(1));
    return r;
}

inline Vec128 simd_dup_elem(const Vec128& src, u8 esize, u8 idx, bool q) {
    Vec128 r{};
    const unsigned bytes = q ? 16u : 8u;
    const unsigned eb = 1u << esize;
    for (unsigned off = 0; off < bytes; off += eb) {
        std::memcpy(r.raw + off, src.raw + static_cast<unsigned>(idx) * eb, eb);
    }
    return r;
}

inline Vec128 simd_dup_gpr(u64 val, u8 esize, bool q) {
    Vec128 r{};
    const unsigned bytes = q ? 16u : 8u;
    const unsigned eb = 1u << esize;
    for (unsigned off = 0; off < bytes; off += eb) {
        std::memcpy(r.raw + off, &val, eb);
    }
    return r;
}

inline void simd_ins_elem(Vec128& dst, const Vec128& src, u8 esize, u8 dst_idx, u8 src_idx) {
    const unsigned eb = 1u << esize;
    std::memmove(dst.raw + static_cast<unsigned>(dst_idx) * eb,
                 src.raw + static_cast<unsigned>(src_idx) * eb, eb);
}

inline void simd_ins_gpr(Vec128& dst, u64 val, u8 esize, u8 dst_idx) {
    const unsigned eb = 1u << esize;
    std::memcpy(dst.raw + static_cast<unsigned>(dst_idx) * eb, &val, eb);
}

inline u64 simd_umov(const Vec128& src, u8 esize, u8 idx) {
    switch (esize) {
        case 0: return src.u8_at(idx);
        case 1: return src.u16_at(idx);
        case 2: return src.u32_at(idx);
        case 3: return src.u64_at(idx);
    }
    return 0;
}

inline u64 simd_smov(const Vec128& src, u8 esize, u8 idx, bool sf64) {
    i64 v = 0;
    switch (esize) {
        case 0: v = src.i8_at(idx); break;
        case 1: v = src.i16_at(idx); break;
        case 2: v = src.i32_at(idx); break;
        case 3: v = src.i64_at(idx); break;
    }
    return sf64 ? static_cast<u64>(v) : static_cast<u64>(static_cast<u32>(v));
}

inline Vec128 simd_ext(const Vec128& rn, const Vec128& rm, u8 idx, bool q) {
    Vec128 r{};
    const unsigned bytes = q ? 16u : 8u;
    u8 tmp[32];
    std::memcpy(tmp, rn.raw, bytes);
    std::memcpy(tmp + bytes, rm.raw, bytes);
    std::memcpy(r.raw, tmp + idx, bytes);
    return r;
}

inline Vec128 simd_rev64(const Vec128& src, u8 esize, bool q) {
    Vec128 r{};
    const unsigned blocks = q ? 2u : 1u;
    const unsigned eb = 1u << esize;
    const unsigned per = 8u / eb;
    for (unsigned b = 0; b < blocks; ++b) {
        for (unsigned i = 0; i < per; ++i) {
            std::memcpy(r.raw + b * 8u + i * eb, src.raw + b * 8u + (per - 1u - i) * eb, eb);
        }
    }
    return r;
}

inline Vec128 simd_tbl(const CpuContext& ctx, u8 rn, u8 reg_cnt, const Vec128& idx, bool q) {
    u8 table[64];
    for (u8 k = 0; k < reg_cnt; ++k) {
        std::memcpy(table + k * 16u, ctx.v[(rn + k) & 31u].raw, 16);
    }
    Vec128 r{};
    const unsigned n = q ? 16u : 8u;
    const unsigned limit = static_cast<unsigned>(reg_cnt) * 16u;
    for (unsigned i = 0; i < n; ++i) {
        const u8 id = idx.raw[i];
        r.raw[i] = (id < limit) ? table[id] : 0u;
    }
    return r;
}

inline Vec128 simd_permute(const Vec128& a, const Vec128& b, u8 esize, bool q, u8 kind) {
    // kind: 0=UZP1, 1=TRN1, 2=ZIP1, 3=UZP2, 4=TRN2, 5=ZIP2
    Vec128 r{};
    const unsigned bytes = q ? 16u : 8u;
    const unsigned eb = 1u << esize;
    const unsigned lanes = bytes / eb;
    const unsigned half = lanes / 2u;
    auto copy_lane = [&](u8* dst_p, unsigned di, const u8* src_p, unsigned si) {
        std::memcpy(dst_p + di * eb, src_p + si * eb, eb);
    };
    switch (kind) {
        case 0:  // UZP1
            for (unsigned i = 0; i < half; ++i) copy_lane(r.raw, i, a.raw, i * 2);
            for (unsigned i = 0; i < half; ++i) copy_lane(r.raw, half + i, b.raw, i * 2);
            break;
        case 3:  // UZP2
            for (unsigned i = 0; i < half; ++i) copy_lane(r.raw, i, a.raw, i * 2 + 1);
            for (unsigned i = 0; i < half; ++i) copy_lane(r.raw, half + i, b.raw, i * 2 + 1);
            break;
        case 1:  // TRN1
            for (unsigned i = 0; i < half; ++i) {
                copy_lane(r.raw, i * 2, a.raw, i * 2);
                copy_lane(r.raw, i * 2 + 1, b.raw, i * 2);
            }
            break;
        case 4:  // TRN2
            for (unsigned i = 0; i < half; ++i) {
                copy_lane(r.raw, i * 2, a.raw, i * 2 + 1);
                copy_lane(r.raw, i * 2 + 1, b.raw, i * 2 + 1);
            }
            break;
        case 2:  // ZIP1
            for (unsigned i = 0; i < half; ++i) {
                copy_lane(r.raw, i * 2, a.raw, i);
                copy_lane(r.raw, i * 2 + 1, b.raw, i);
            }
            break;
        case 5:  // ZIP2
            for (unsigned i = 0; i < half; ++i) {
                copy_lane(r.raw, i * 2, a.raw, half + i);
                copy_lane(r.raw, i * 2 + 1, b.raw, half + i);
            }
            break;
    }
    return r;
}

// Vector Floating-Point Binary Ops (mode: 0=FADD, 1=FSUB, 2=FMUL, 3=FDIV, 4=FMAX, 5=FMIN, 6=FADDP, 7=FRECPS, 8=FRSQRTS)
inline Vec128 simd_fp_bin(const Vec128& a, const Vec128& b, u8 esize, bool q, u8 mode) {
    Vec128 r{};
    if (esize == 2) {
        const unsigned n = q ? 4u : 2u;
        if (mode == 6) {  // FADDP
            for (unsigned i = 0; i < n / 2; ++i) r.set_f32(i, a.f32_at(2 * i) + a.f32_at(2 * i + 1));
            for (unsigned i = 0; i < n / 2; ++i) r.set_f32(n / 2 + i, b.f32_at(2 * i) + b.f32_at(2 * i + 1));
            return r;
        }
        for (unsigned i = 0; i < n; ++i) {
            const float x = a.f32_at(i), y = b.f32_at(i);
            float o = 0.0f;
            switch (mode) {
                case 0: o = x + y; break;
                case 1: o = x - y; break;
                case 2: o = x * y; break;
                case 3: o = x / y; break;
                case 4: o = fmax_arm(x, y); break;
                case 5: o = fmin_arm(x, y); break;
                case 7: o = frecps_arm(x, y); break;
                case 8: o = frsqrts_arm(x, y); break;
            }
            r.set_f32(i, o);
        }
    } else {
        const unsigned n = q ? 2u : 1u;
        if (mode == 6) {
            r.set_f64(0, a.f64_at(0) + a.f64_at(1));
            if (q) r.set_f64(1, b.f64_at(0) + b.f64_at(1));
            return r;
        }
        for (unsigned i = 0; i < n; ++i) {
            const double x = a.f64_at(i), y = b.f64_at(i);
            double o = 0.0;
            switch (mode) {
                case 0: o = x + y; break;
                case 1: o = x - y; break;
                case 2: o = x * y; break;
                case 3: o = x / y; break;
                case 4: o = fmax_arm(x, y); break;
                case 5: o = fmin_arm(x, y); break;
                case 7: o = frecps_arm(x, y); break;
                case 8: o = frsqrts_arm(x, y); break;
            }
            r.set_f64(i, o);
        }
    }
    return r;
}

// FMLA / FMLS round once, after the addition. The game code is built with -mfma: without it std::fma is a slow library call.
inline Vec128 simd_fp_mla(const Vec128& acc, const Vec128& a, const Vec128& b, u8 esize, bool q, bool sub) {
    Vec128 r{};
    if (esize == 2) {
        const unsigned n = q ? 4u : 2u;
        for (unsigned i = 0; i < n; ++i) {
            r.set_f32(i, std::fma(sub ? -a.f32_at(i) : a.f32_at(i), b.f32_at(i), acc.f32_at(i)));
        }
    } else {
        const unsigned n = q ? 2u : 1u;
        for (unsigned i = 0; i < n; ++i) {
            r.set_f64(i, std::fma(sub ? -a.f64_at(i) : a.f64_at(i), b.f64_at(i), acc.f64_at(i)));
        }
    }
    return r;
}

inline Vec128 simd_fp_elem(const Vec128& acc, const Vec128& a, const Vec128& b, u8 esize, u8 idx, bool q, u8 mode) {
    // mode: 0=FMUL, 1=FMLA, 2=FMLS
    Vec128 r{};
    if (esize == 2) {
        const unsigned n = q ? 4u : 2u;
        const float s = b.f32_at(idx);
        for (unsigned i = 0; i < n; ++i) {
            const float x = a.f32_at(i);
            if (mode == 0) r.set_f32(i, x * s);
            else r.set_f32(i, std::fma(mode == 1 ? x : -x, s, acc.f32_at(i)));
        }
    } else {
        const unsigned n = q ? 2u : 1u;
        const double s = b.f64_at(idx);
        for (unsigned i = 0; i < n; ++i) {
            const double x = a.f64_at(i);
            if (mode == 0) r.set_f64(i, x * s);
            else r.set_f64(i, std::fma(mode == 1 ? x : -x, s, acc.f64_at(i)));
        }
    }
    return r;
}

inline Vec128 simd_fp_unary(const Vec128& a, u8 esize, bool q, u8 mode) {
    // mode: 0=FABS, 1=FNEG, 2=FSQRT, 3=SCVTF, 4=UCVTF, 5=FRECPE, 6=FRSQRTE
    Vec128 r{};
    if (esize == 2) {
        const unsigned n = q ? 4u : 2u;
        for (unsigned i = 0; i < n; ++i) {
            switch (mode) {
                case 0: r.set_f32(i, std::fabs(a.f32_at(i))); break;
                case 1: r.set_f32(i, -a.f32_at(i)); break;
                case 2: r.set_f32(i, std::sqrt(a.f32_at(i))); break;
                case 3: r.set_f32(i, static_cast<float>(a.i32_at(i))); break;
                case 4: r.set_f32(i, static_cast<float>(a.u32_at(i))); break;
                case 5: r.set_f32(i, frecpe_arm(a.f32_at(i))); break;
                case 6: r.set_f32(i, frsqrte_arm(a.f32_at(i))); break;
            }
        }
    } else {
        const unsigned n = q ? 2u : 1u;
        for (unsigned i = 0; i < n; ++i) {
            switch (mode) {
                case 0: r.set_f64(i, std::fabs(a.f64_at(i))); break;
                case 1: r.set_f64(i, -a.f64_at(i)); break;
                case 2: r.set_f64(i, std::sqrt(a.f64_at(i))); break;
                case 3: r.set_f64(i, static_cast<double>(a.i64_at(i))); break;
                case 4: r.set_f64(i, static_cast<double>(a.u64_at(i))); break;
                case 5: r.set_f64(i, frecpe_arm(a.f64_at(i))); break;
                case 6: r.set_f64(i, frsqrte_arm(a.f64_at(i))); break;
            }
        }
    }
    return r;
}

inline Vec128 simd_fp_cmp(const Vec128& a, const Vec128& b, u8 esize, bool q, u8 mode, bool vs_zero) {
    // mode: 0=EQ, 1=GE, 2=GT, 3=LE, 4=LT
    Vec128 r{};
    if (esize == 2) {
        const unsigned n = q ? 4u : 2u;
        for (unsigned i = 0; i < n; ++i) {
            const float x = a.f32_at(i);
            const float y = vs_zero ? 0.0f : b.f32_at(i);
            bool t = false;
            switch (mode) {
                case 0: t = (x == y); break;
                case 1: t = (x >= y); break;
                case 2: t = (x > y); break;
                case 3: t = (x <= y); break;
                case 4: t = (x < y); break;
            }
            r.set_u32(i, t ? 0xFFFFFFFFu : 0u);
        }
    } else {
        const unsigned n = q ? 2u : 1u;
        for (unsigned i = 0; i < n; ++i) {
            const double x = a.f64_at(i);
            const double y = vs_zero ? 0.0 : b.f64_at(i);
            bool t = false;
            switch (mode) {
                case 0: t = (x == y); break;
                case 1: t = (x >= y); break;
                case 2: t = (x > y); break;
                case 3: t = (x <= y); break;
                case 4: t = (x < y); break;
            }
            r.set_u64(i, t ? ~0ULL : 0ULL);
        }
    }
    return r;
}

inline Vec128 simd_int_bin(const Vec128& a, const Vec128& b, u8 esize, bool q, u8 mode) {
    // mode: 0=ADD, 1=SUB, 2=CMEQ, 3=CMGT(signed), 4=CMHI(unsigned)
    Vec128 r{};
    const unsigned bytes = q ? 16u : 8u;
    const unsigned eb = 1u << esize;
    const unsigned lanes = bytes / eb;
    for (unsigned i = 0; i < lanes; ++i) {
        if (esize == 0) {
            const u8 x = a.u8_at(i), y = b.u8_at(i);
            u8 o = 0;
            if (mode == 0) o = static_cast<u8>(x + y);
            else if (mode == 1) o = static_cast<u8>(x - y);
            else if (mode == 2) o = (x == y) ? 0xFFu : 0u;
            else if (mode == 3) o = (static_cast<i8>(x) > static_cast<i8>(y)) ? 0xFFu : 0u;
            else if (mode == 4) o = (x > y) ? 0xFFu : 0u;
            r.set_u8(i, o);
        } else if (esize == 1) {
            const u16 x = a.u16_at(i), y = b.u16_at(i);
            u16 o = 0;
            if (mode == 0) o = static_cast<u16>(x + y);
            else if (mode == 1) o = static_cast<u16>(x - y);
            else if (mode == 2) o = (x == y) ? 0xFFFFu : 0u;
            else if (mode == 3) o = (static_cast<i16>(x) > static_cast<i16>(y)) ? 0xFFFFu : 0u;
            else if (mode == 4) o = (x > y) ? 0xFFFFu : 0u;
            r.set_u16(i, o);
        } else if (esize == 2) {
            const u32 x = a.u32_at(i), y = b.u32_at(i);
            u32 o = 0;
            if (mode == 0) o = x + y;
            else if (mode == 1) o = x - y;
            else if (mode == 2) o = (x == y) ? 0xFFFFFFFFu : 0u;
            else if (mode == 3) o = (static_cast<i32>(x) > static_cast<i32>(y)) ? 0xFFFFFFFFu : 0u;
            else if (mode == 4) o = (x > y) ? 0xFFFFFFFFu : 0u;
            r.set_u32(i, o);
        } else {
            const u64 x = a.u64_at(i), y = b.u64_at(i);
            u64 o = 0;
            if (mode == 0) o = x + y;
            else if (mode == 1) o = x - y;
            else if (mode == 2) o = (x == y) ? ~0ULL : 0ULL;
            else if (mode == 3) o = (static_cast<i64>(x) > static_cast<i64>(y)) ? ~0ULL : 0ULL;
            else if (mode == 4) o = (x > y) ? ~0ULL : 0ULL;
            r.set_u64(i, o);
        }
    }
    return r;
}

inline Vec128 simd_shift_imm(const Vec128& a, u32 immhb, bool q, u8 mode) {
    // mode: 0=SHL, 1=SSHR, 2=SRSHR, 3=SSHLL, 4=USHLL, 5=SQRSHRN, 6=FCVTZS_FIXED
    Vec128 r{};
    const u32 immh = (immhb >> 3) & 0xFu;
    u8 esize = 0;
    if (immh & 8u) esize = 3;
    else if (immh & 4u) esize = 2;
    else if (immh & 2u) esize = 1;
    else esize = 0;
    const u32 ebits = 8u << esize;

    if (mode == 0) {  // SHL
        const u32 sh = immhb - ebits;
        const unsigned lanes = (q ? 16u : 8u) / (1u << esize);
        for (unsigned i = 0; i < lanes; ++i) {
            if (esize == 0) r.set_u8(i, static_cast<u8>(a.u8_at(i) << sh));
            else if (esize == 1) r.set_u16(i, static_cast<u16>(a.u16_at(i) << sh));
            else if (esize == 2) r.set_u32(i, a.u32_at(i) << sh);
            else r.set_u64(i, a.u64_at(i) << sh);
        }
        return r;
    }
    if (mode == 1 || mode == 2) {  // SSHR / SRSHR
        const u32 sh = 2u * ebits - immhb;
        const bool round = (mode == 2);
        const unsigned lanes = (q ? 16u : 8u) / (1u << esize);
        const __int128 add = round ? (static_cast<__int128>(1) << (sh - 1u)) : static_cast<__int128>(0);
        for (unsigned i = 0; i < lanes; ++i) {
            if (esize == 0) r.set_i8(i, static_cast<i8>((static_cast<i64>(a.i8_at(i)) + static_cast<i64>(add)) >> sh));
            else if (esize == 1) r.set_i16(i, static_cast<i16>((static_cast<i64>(a.i16_at(i)) + static_cast<i64>(add)) >> sh));
            else if (esize == 2) r.set_i32(i, static_cast<i32>((static_cast<i64>(a.i32_at(i)) + static_cast<i64>(add)) >> sh));
            else r.set_i64(i, static_cast<i64>((static_cast<__int128>(a.i64_at(i)) + add) >> sh));
        }
        return r;
    }
    if (mode == 3 || mode == 4) {  // SSHLL / USHLL (part2 if q==1)
        const u32 sh = immhb - ebits;
        const unsigned base_off = q ? 8u : 0u;
        const unsigned lanes = 8u / (1u << esize);
        for (unsigned i = 0; i < lanes; ++i) {
            if (esize == 0) {
                const u16 v = (mode == 3) ? static_cast<u16>(static_cast<i16>(a.i8_at(base_off + i)))
                                          : static_cast<u16>(a.u8_at(base_off + i));
                r.set_u16(i, static_cast<u16>(v << sh));
            } else if (esize == 1) {
                const u32 v = (mode == 3) ? static_cast<u32>(static_cast<i32>(a.i16_at(base_off / 2 + i)))
                                          : static_cast<u32>(a.u16_at(base_off / 2 + i));
                r.set_u32(i, v << sh);
            } else {
                const u64 v = (mode == 3) ? static_cast<u64>(static_cast<i64>(a.i32_at(base_off / 4 + i)))
                                          : static_cast<u64>(a.u32_at(base_off / 4 + i));
                r.set_u64(i, v << sh);
            }
        }
        return r;
    }
    if (mode == 5) {  // SQRSHRN / SQRSHRN2 (saturating signed rounding shift right narrow)
        const u32 sh = 2u * ebits - immhb;
        const unsigned lanes = 8u / (1u << esize);
        const i64 add = 1LL << (sh - 1);
        for (unsigned i = 0; i < lanes; ++i) {
            if (esize == 0) {
                const i64 v = (static_cast<i64>(a.i16_at(i)) + add) >> sh;
                r.set_i8(i, static_cast<i8>(std::clamp<i64>(v, -128, 127)));
            } else if (esize == 1) {
                const i64 v = (static_cast<i64>(a.i32_at(i)) + add) >> sh;
                r.set_i16(i, static_cast<i16>(std::clamp<i64>(v, -32768, 32767)));
            } else {
                const __int128 v = (static_cast<__int128>(a.i64_at(i)) + add) >> sh;
                const i64 c = static_cast<i64>(std::clamp<__int128>(v, std::numeric_limits<i32>::min(), std::numeric_limits<i32>::max()));
                r.set_i32(i, static_cast<i32>(c));
            }
        }
        return r;
    }
    if (mode == 6) {  // FCVTZS (vector fixed-point)
        const u32 fbits = 2u * ebits - immhb;
        const double scale = std::ldexp(1.0, static_cast<int>(fbits));
        if (esize == 2) {
            const unsigned n = q ? 4u : 2u;
            for (unsigned i = 0; i < n; ++i) r.set_i32(i, fcvt_to_i32(static_cast<double>(a.f32_at(i)) * scale, 0));
        } else {
            const unsigned n = q ? 2u : 1u;
            for (unsigned i = 0; i < n; ++i) r.set_i64(i, fcvt_to_i64(a.f64_at(i) * scale, 0));
        }
        return r;
    }
    return r;
}

inline Vec128 simd_smull(const Vec128& acc, const Vec128& a, const Vec128& b, u8 esize, bool part2, bool mls) {
    Vec128 r{};
    const unsigned base = part2 ? (8u / (1u << esize)) : 0u;
    const unsigned lanes = 8u / (1u << esize);
    for (unsigned i = 0; i < lanes; ++i) {
        if (esize == 0) {
            const i16 p = static_cast<i16>(a.i8_at(base + i)) * static_cast<i16>(b.i8_at(base + i));
            r.set_i16(i, mls ? static_cast<i16>(acc.i16_at(i) - p) : p);
        } else if (esize == 1) {
            const i32 p = static_cast<i32>(a.i16_at(base + i)) * static_cast<i32>(b.i16_at(base + i));
            r.set_i32(i, mls ? (acc.i32_at(i) - p) : p);
        } else {
            const i64 p = static_cast<i64>(a.i32_at(base + i)) * static_cast<i64>(b.i32_at(base + i));
            r.set_i64(i, mls ? (acc.i64_at(i) - p) : p);
        }
    }
    return r;
}

inline void simd_xtn(Vec128& dst, const Vec128& src, u8 esize, bool part2, bool sat_signed) {
    // Copy source first so in-place aliasing (e.g. SQXTN V0.4H, V0.4S) does not clobber src before reading.
    const Vec128 in = src;
    if (!part2) dst.clear();
    const unsigned off = part2 ? (8u / (1u << esize)) : 0u;
    const unsigned lanes = 8u / (1u << esize);
    for (unsigned i = 0; i < lanes; ++i) {
        if (esize == 0) {
            const i16 v = in.i16_at(i);
            dst.set_i8(off + i, sat_signed ? static_cast<i8>(std::clamp<i16>(v, -128, 127)) : static_cast<i8>(v));
        } else if (esize == 1) {
            const i32 v = in.i32_at(i);
            dst.set_i16(off + i, sat_signed ? static_cast<i16>(std::clamp<i32>(v, -32768, 32767)) : static_cast<i16>(v));
        } else {
            const i64 v = in.i64_at(i);
            dst.set_i32(off + i, sat_signed ? static_cast<i32>(std::clamp<i64>(v, std::numeric_limits<i32>::min(), std::numeric_limits<i32>::max()))
                                            : static_cast<i32>(v));
        }
    }
}

inline void simd_ld4_mult(CpuContext& ctx, u8 rt, u64 addr, u8 esize, bool q) {
    const unsigned eb = 1u << esize;
    const unsigned lanes = (q ? 16u : 8u) / eb;
    for (u8 r = 0; r < 4; ++r) ctx.v[(rt + r) & 31u].clear();
    for (unsigned i = 0; i < lanes; ++i) {
        for (u8 r = 0; r < 4; ++r) {
            std::memcpy(ctx.v[(rt + r) & 31u].raw + i * eb,
                        g_mem_base + addr + (i * 4u + r) * eb, eb);
        }
    }
}

}  // namespace b2::rt
