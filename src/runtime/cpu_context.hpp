#pragma once

#include <cstdint>
#include <cstring>

namespace b2::rt {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using i8 = std::int8_t;
using i16 = std::int16_t;
using i32 = std::int32_t;
using i64 = std::int64_t;

// Strict-aliasing-clean 128-bit NEON / FP register.
struct alignas(16) Vec128 {
    u8 raw[16]{};

    inline void clear() { std::memset(raw, 0, 16); }
    inline void clear_hi64() { std::memset(raw + 8, 0, 8); }

    template <typename T>
    inline T get(unsigned lane) const {
        T val{};
        std::memcpy(&val, raw + lane * sizeof(T), sizeof(T));
        return val;
    }

    template <typename T>
    inline void set(unsigned lane, T val) {
        std::memcpy(raw + lane * sizeof(T), &val, sizeof(T));
    }

    template <typename T>
    inline void set_scalar_zero(T val) {
        clear();
        std::memcpy(raw, &val, sizeof(T));
    }

    inline u8  u8_at(unsigned i)  const { return get<u8>(i); }
    inline i8  i8_at(unsigned i)  const { return get<i8>(i); }
    inline u16 u16_at(unsigned i) const { return get<u16>(i); }
    inline i16 i16_at(unsigned i) const { return get<i16>(i); }
    inline u32 u32_at(unsigned i) const { return get<u32>(i); }
    inline i32 i32_at(unsigned i) const { return get<i32>(i); }
    inline u64 u64_at(unsigned i) const { return get<u64>(i); }
    inline i64 i64_at(unsigned i) const { return get<i64>(i); }
    inline float  f32_at(unsigned i) const { return get<float>(i); }
    inline double f64_at(unsigned i) const { return get<double>(i); }

    inline void set_u8(unsigned i, u8 v)    { set<u8>(i, v); }
    inline void set_i8(unsigned i, i8 v)    { set<i8>(i, v); }
    inline void set_u16(unsigned i, u16 v)  { set<u16>(i, v); }
    inline void set_i16(unsigned i, i16 v)  { set<i16>(i, v); }
    inline void set_u32(unsigned i, u32 v)  { set<u32>(i, v); }
    inline void set_i32(unsigned i, i32 v)  { set<i32>(i, v); }
    inline void set_u64(unsigned i, u64 v)  { set<u64>(i, v); }
    inline void set_i64(unsigned i, i64 v)  { set<i64>(i, v); }
    inline void set_f32(unsigned i, float v)  { set<float>(i, v); }
    inline void set_f64(unsigned i, double v) { set<double>(i, v); }
};

static_assert(sizeof(Vec128) == 16 && alignof(Vec128) == 16);

// Per-thread AArch64 architectural state (NZCV flags live as local vars inside lifted functions).
struct alignas(64) CpuContext {
    u64 x[32]{};       // x[0..30], x[31] = SP
    Vec128 v[32]{};    // v0..v31 (128-bit NEON/FP)

    // LL/SC exclusive reservation state (ARMv8.0-A LDAXR/STLXR/LDAXP/STLXP)
    u64 excl_addr = 0;
    u64 excl_val_lo = 0;
    u64 excl_val_hi = 0;
    u8  excl_size = 0;

    u32 fpcr = 0;
    u32 fpsr = 0;

    inline u64& sp() { return x[31]; }
    inline u64  sp() const { return x[31]; }
    inline u64& lr() { return x[30]; }
    inline u64  lr() const { return x[30]; }
};

using RecompFn = void (*)(CpuContext&);

}  // namespace b2::rt
