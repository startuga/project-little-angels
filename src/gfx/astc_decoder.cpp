#include "gfx/astc_decoder.hpp"

#include <algorithm>
#include <array>
#include <cstring>

namespace b2::gfx {

namespace {

// =============================================================================
// Bitstream reader over a 128-bit ASTC block
// =============================================================================

struct Bits128 {
    u64 lo = 0;
    u64 hi = 0;

    static Bits128 from_bytes(const u8 b[16]) {
        Bits128 r{};
        std::memcpy(&r.lo, b, 8);
        std::memcpy(&r.hi, b + 8, 8);
        return r;
    }

    u32 read(u32 pos, u32 count) const {
        if (count == 0 || pos >= 128) return 0;
        if (pos + count > 128) count = 128 - pos;
        const u64 mask = (count >= 64) ? ~0ULL : ((1ULL << count) - 1ULL);
        if (pos >= 64) {
            return static_cast<u32>((hi >> (pos - 64)) & mask);
        }
        if (pos + count <= 64) {
            return static_cast<u32>((lo >> pos) & mask);
        }
        const u32 lo_bits = 64 - pos;
        const u64 v = (lo >> pos) | (hi << lo_bits);
        return static_cast<u32>(v & mask);
    }

    // Reverse all 128 bits (ASTC weight ISE streams are stored MSB-down from bit 127).
    Bits128 reversed() const {
        auto rev64 = [](u64 x) -> u64 {
            x = ((x & 0x5555555555555555ULL) << 1) | ((x >> 1) & 0x5555555555555555ULL);
            x = ((x & 0x3333333333333333ULL) << 2) | ((x >> 2) & 0x3333333333333333ULL);
            x = ((x & 0x0F0F0F0F0F0F0F0FULL) << 4) | ((x >> 4) & 0x0F0F0F0F0F0F0F0FULL);
            x = ((x & 0x00FF00FF00FF00FFULL) << 8) | ((x >> 8) & 0x00FF00FF00FF00FFULL);
            x = ((x & 0x0000FFFF0000FFFFULL) << 16) | ((x >> 16) & 0x0000FFFF0000FFFFULL);
            return (x << 32) | (x >> 32);
        };
        return {rev64(hi), rev64(lo)};
    }
};

// =============================================================================
// Bounded Integer Sequence Encoding (BISE: Bits, Trits, Quints)
// =============================================================================

struct IseEncoding {
    u32 max_val;  // Range is [0..max_val]
    u32 bits;     // Direct bits per symbol
    u32 trits;    // 0 or 1
    u32 quints;   // 0 or 1
};

// All 21 ASTC ISE quantization levels (indices 0..20)
constexpr IseEncoding kIseTable[21] = {
    {  1, 1, 0, 0},  //  0: 1b
    {  2, 0, 1, 0},  //  1: 1T
    {  3, 2, 0, 0},  //  2: 2b
    {  4, 0, 0, 1},  //  3: 1Q
    {  5, 1, 1, 0},  //  4: 1T+1b  (first valid color range)
    {  7, 3, 0, 0},  //  5: 3b
    {  9, 1, 0, 1},  //  6: 1Q+1b
    { 11, 2, 1, 0},  //  7: 1T+2b
    { 15, 4, 0, 0},  //  8: 4b
    { 19, 2, 0, 1},  //  9: 1Q+2b
    { 23, 3, 1, 0},  // 10: 1T+3b
    { 31, 5, 0, 0},  // 11: 5b     (last valid weight range)
    { 39, 3, 0, 1},  // 12: 1Q+3b
    { 47, 4, 1, 0},  // 13: 1T+4b
    { 63, 6, 0, 0},  // 14: 6b
    { 79, 4, 0, 1},  // 15: 1Q+4b
    { 95, 5, 1, 0},  // 16: 1T+5b
    {127, 7, 0, 0},  // 17: 7b
    {159, 5, 0, 1},  // 18: 1Q+5b
    {191, 6, 1, 0},  // 19: 1T+6b
    {255, 8, 0, 0},  // 20: 8b
};

u32 ise_bit_count(u32 count, const IseEncoding& e) {
    if (e.trits) {
        return ((count * 8u + 4u) / 5u) + count * e.bits;
    }
    if (e.quints) {
        return ((count * 7u + 2u) / 3u) + count * e.bits;
    }
    return count * e.bits;
}

void decode_trit_block(u32 T, u32 t[5]) {
    u32 C = 0;
    if (((T >> 2) & 7u) == 7u) {
        C = (((T >> 5) & 7u) << 2) | (T & 3u);
        t[4] = 2;
        t[3] = 2;
    } else {
        C = T & 0x1Fu;
        if (((T >> 5) & 3u) == 3u) {
            t[4] = 2;
            t[3] = (T >> 7) & 1u;
        } else {
            t[4] = (T >> 7) & 1u;
            t[3] = (T >> 5) & 3u;
        }
    }
    if ((C & 3u) == 3u) {
        t[2] = 2;
        t[1] = (C >> 4) & 1u;
        const u32 c3 = (C >> 3) & 1u;
        const u32 c2 = (C >> 2) & 1u;
        t[0] = (c3 << 1) | (c2 & (1u ^ c3));
    } else if (((C >> 2) & 3u) == 3u) {
        t[2] = 2;
        t[1] = 2;
        t[0] = C & 3u;
    } else {
        t[2] = (C >> 4) & 1u;
        t[1] = (C >> 2) & 3u;
        const u32 c1 = (C >> 1) & 1u;
        const u32 c0 = C & 1u;
        t[0] = (c1 << 1) | (c0 & (1u ^ c1));
    }
}

void decode_quint_block(u32 Q, u32 q[3]) {
    if (((Q >> 1) & 3u) == 3u && ((Q >> 5) & 3u) == 0u) {
        const u32 q0b = Q & 1u;
        q[2] = (q0b << 2) | ((((Q >> 4) & 1u) & (1u ^ q0b)) << 1) | (((Q >> 3) & 1u) & (1u ^ q0b));
        q[1] = 4;
        q[0] = 4;
        return;
    }
    u32 C = 0;
    if (((Q >> 1) & 3u) == 3u) {
        q[2] = 4;
        C = (((Q >> 3) & 3u) << 3) | ((~(Q >> 5) & 3u) << 1) | (Q & 1u);
    } else {
        q[2] = (Q >> 5) & 3u;
        C = Q & 0x1Fu;
    }
    if ((C & 7u) == 5u) {
        q[1] = 4;
        q[0] = (C >> 3) & 3u;
    } else {
        q[1] = (C >> 3) & 3u;
        q[0] = C & 7u;
    }
}

void decode_ise(const Bits128& stream, u32 start_bit, u32 count, const IseEncoding& e, u32* out) {
    u32 pos = start_bit;
    if (!e.trits && !e.quints) {
        for (u32 i = 0; i < count; ++i) {
            out[i] = stream.read(pos, e.bits);
            pos += e.bits;
        }
        return;
    }
    if (e.trits) {
        for (u32 i = 0; i < count; i += 5) {
            u32 m[5]{};
            u32 T = 0;
            const u32 n = std::min(5u, count - i);
            m[0] = stream.read(pos, e.bits); pos += e.bits;
            T |= stream.read(pos, 2) << 0;   pos += 2;
            if (n > 1) {
                m[1] = stream.read(pos, e.bits); pos += e.bits;
                T |= stream.read(pos, 2) << 2;   pos += 2;
            }
            if (n > 2) {
                m[2] = stream.read(pos, e.bits); pos += e.bits;
                T |= stream.read(pos, 1) << 4;   pos += 1;
            }
            if (n > 3) {
                m[3] = stream.read(pos, e.bits); pos += e.bits;
                T |= stream.read(pos, 2) << 5;   pos += 2;
            }
            if (n > 4) {
                m[4] = stream.read(pos, e.bits); pos += e.bits;
                T |= stream.read(pos, 1) << 7;   pos += 1;
            }
            u32 t[5]{};
            decode_trit_block(T, t);
            for (u32 j = 0; j < n; ++j) {
                out[i + j] = (t[j] << e.bits) | m[j];
            }
        }
        return;
    }
    // Quints (3 symbols per block)
    for (u32 i = 0; i < count; i += 3) {
        u32 m[3]{};
        u32 Q = 0;
        const u32 n = std::min(3u, count - i);
        m[0] = stream.read(pos, e.bits); pos += e.bits;
        Q |= stream.read(pos, 3) << 0;   pos += 3;
        if (n > 1) {
            m[1] = stream.read(pos, e.bits); pos += e.bits;
            Q |= stream.read(pos, 2) << 3;   pos += 2;
        }
        if (n > 2) {
            m[2] = stream.read(pos, e.bits); pos += e.bits;
            Q |= stream.read(pos, 2) << 5;   pos += 2;
        }
        u32 q[3]{};
        decode_quint_block(Q, q);
        for (u32 j = 0; j < n; ++j) {
            out[i + j] = (q[j] << e.bits) | m[j];
        }
    }
}

// =============================================================================
// Weight & Color Unquantization (Khronos ASTC LDR Specification)
// =============================================================================

u32 unquantize_weight(u32 v, u32 range_idx) {
    u32 u = 0;
    switch (range_idx) {
        case 0:  u = v ? 63u : 0u; break;                          // 1b
        case 1:  u = (v == 0) ? 0u : (v == 1 ? 32u : 63u); break;  // 1T
        case 2:  u = (v << 4) | (v << 2) | v; break;               // 2b
        case 3: {                                                  // 1Q
            static constexpr u32 kQ[5] = {0, 16, 32, 47, 63};
            u = kQ[std::min(v, 4u)];
            break;
        }
        case 4: {  // 1T+1b (C=50)
            const u32 D = v >> 1;
            const u32 A = (v & 1u) ? 0x7Fu : 0u;
            u = (A & 0x20u) | (((D * 50u) ^ A) >> 2);
            break;
        }
        case 5:  u = (v << 3) | v; break;                          // 3b
        case 6: {  // 1Q+1b (C=28)
            const u32 D = v >> 1;
            const u32 A = (v & 1u) ? 0x7Fu : 0u;
            u = (A & 0x20u) | (((D * 28u) ^ A) >> 2);
            break;
        }
        case 7: {  // 1T+2b (C=23)
            const u32 D = v >> 2;
            const u32 b = (v >> 1) & 1u;
            const u32 A = (v & 1u) ? 0x7Fu : 0u;
            const u32 B = (b << 6) | (b << 2) | b;
            u = (A & 0x20u) | (((D * 23u + B) ^ A) >> 2);
            break;
        }
        case 8:  u = (v << 2) | (v >> 2); break;                   // 4b
        case 9: {  // 1Q+2b (C=13)
            const u32 D = v >> 2;
            const u32 b = (v >> 1) & 1u;
            const u32 A = (v & 1u) ? 0x7Fu : 0u;
            const u32 B = (b << 6) | (b << 1);
            u = (A & 0x20u) | (((D * 13u + B) ^ A) >> 2);
            break;
        }
        case 10: { // 1T+3b (C=11)
            const u32 D = v >> 3;
            const u32 c = (v >> 2) & 1u;
            const u32 b = (v >> 1) & 1u;
            const u32 A = (v & 1u) ? 0x7Fu : 0u;
            const u32 B = (c << 6) | (b << 5) | (c << 1) | b;
            u = (A & 0x20u) | (((D * 11u + B) ^ A) >> 2);
            break;
        }
        case 11: u = (v << 1) | (v >> 4); break;                   // 5b
        default: u = 0; break;
    }
    if (u > 32u) u += 1u;
    return u;
}

u32 unquantize_color(u32 v, u32 range_idx) {
    auto tq = [](u32 D, u32 C, u32 B, u32 a) -> u32 {
        const u32 A = a ? 0x1FFu : 0u;
        const u32 T = (D * C + B) ^ A;
        return (A & 0x80u) | (T >> 2);
    };
    const u32 a = v & 1u;
    const u32 b = (v >> 1) & 1u;
    const u32 c = (v >> 2) & 1u;
    const u32 d = (v >> 3) & 1u;
    const u32 e = (v >> 4) & 1u;
    const u32 f = (v >> 5) & 1u;
    switch (range_idx) {
        case 4:  return tq(v >> 1, 204u, 0u, a);
        case 5:  return (v << 5) | (v << 2) | (v >> 1);
        case 6:  return tq(v >> 1, 113u, 0u, a);
        case 7:  return tq(v >> 2, 93u, (b << 8) | (b << 4) | (b << 2) | (b << 1), a);
        case 8:  return (v << 4) | v;
        case 9:  return tq(v >> 2, 54u, (b << 8) | (b << 3) | (b << 2), a);
        case 10: return tq(v >> 3, 44u, (c << 8) | (b << 7) | (c << 3) | (b << 2) | (c << 1) | b, a);
        case 11: return (v << 3) | (v >> 2);
        case 12: return tq(v >> 3, 26u, (c << 8) | (b << 7) | (c << 2) | (b << 1), a);
        case 13: return tq(v >> 4, 22u, (d << 8) | (c << 7) | (b << 6) | (d << 2) | (c << 1) | b, a);
        case 14: return (v << 2) | (v >> 4);
        case 15: return tq(v >> 4, 13u, (d << 8) | (c << 7) | (b << 6) | (d << 1) | c, a);
        case 16: return tq(v >> 5, 11u, (e << 8) | (d << 7) | (c << 6) | (b << 5) | (e << 1) | d, a);
        case 17: return (v << 1) | (v >> 6);
        case 18: return tq(v >> 5, 6u, (e << 8) | (d << 7) | (c << 6) | (b << 5) | e, a);
        case 19: return tq(v >> 6, 5u, (f << 8) | (e << 7) | (d << 6) | (c << 5) | (b << 4) | f, a);
        case 20: return v & 0xFFu;
        default: return 0u;
    }
}

// =============================================================================
// Partition Selection (Khronos ASTC Spec hash52 + select_partition)
// =============================================================================

u32 hash52(u32 p) {
    p ^= p >> 15;
    p -= p << 17;
    p += p << 7;
    p += p << 4;
    p ^= p >> 5;
    p += p << 16;
    p ^= p >> 7;
    p ^= p >> 3;
    p ^= p << 6;
    p ^= p >> 17;
    return p;
}

u32 select_partition_2d(u32 seed, u32 x, u32 y, u32 part_count, bool small_block) {
    if (small_block) {
        x <<= 1;
        y <<= 1;
    }
    seed += (part_count - 1u) * 1024u;
    const u32 rnum = hash52(seed);
    u8 s1  = static_cast<u8>(rnum & 0xFu);
    u8 s2  = static_cast<u8>((rnum >> 4) & 0xFu);
    u8 s3  = static_cast<u8>((rnum >> 8) & 0xFu);
    u8 s4  = static_cast<u8>((rnum >> 12) & 0xFu);
    u8 s5  = static_cast<u8>((rnum >> 16) & 0xFu);
    u8 s6  = static_cast<u8>((rnum >> 20) & 0xFu);
    u8 s7  = static_cast<u8>((rnum >> 24) & 0xFu);
    u8 s8  = static_cast<u8>((rnum >> 28) & 0xFu);
    u8 s9  = static_cast<u8>((rnum >> 18) & 0xFu);
    u8 s10 = static_cast<u8>((rnum >> 22) & 0xFu);
    u8 s11 = static_cast<u8>((rnum >> 26) & 0xFu);
    u8 s12 = static_cast<u8>(((rnum >> 30) | (rnum << 2)) & 0xFu);

    s1 *= s1; s2 *= s2; s3 *= s3; s4 *= s4;
    s5 *= s5; s6 *= s6; s7 *= s7; s8 *= s8;
    s9 *= s9; s10 *= s10; s11 *= s11; s12 *= s12;

    u32 sh1 = 0, sh2 = 0;
    if (seed & 1u) {
        sh1 = (seed & 2u) ? 4u : 5u;
        sh2 = (part_count == 3u) ? 6u : 5u;
    } else {
        sh1 = (part_count == 3u) ? 6u : 5u;
        sh2 = (seed & 2u) ? 4u : 5u;
    }
    const u32 sh3 = (seed & 0x10u) ? sh1 : sh2;

    s1 >>= sh1; s2 >>= sh2; s3 >>= sh1; s4 >>= sh2;
    s5 >>= sh1; s6 >>= sh2; s7 >>= sh1; s8 >>= sh2;
    s9 >>= sh3; s10 >>= sh3; s11 >>= sh3; s12 >>= sh3;

    u32 a = (s1 * x + s2 * y + (rnum >> 14)) & 0x3Fu;
    u32 b = (s3 * x + s4 * y + (rnum >> 10)) & 0x3Fu;
    u32 c = (part_count >= 3u) ? ((s5 * x + s6 * y + (rnum >> 6)) & 0x3Fu) : 0u;
    u32 d = (part_count >= 4u) ? ((s7 * x + s8 * y + (rnum >> 2)) & 0x3Fu) : 0u;
    (void)s9; (void)s10; (void)s11; (void)s12;

    if (a >= b && a >= c && a >= d) return 0u;
    if (b >= c && b >= d) return 1u;
    if (c >= d) return 2u;
    return 3u;
}

// =============================================================================
// Color Endpoint Modes (LDR CEM 0..13)
// =============================================================================

struct Rgba8 {
    i32 r = 0, g = 0, b = 0, a = 255;
};

i32 clamp255(i32 v) { return std::clamp(v, 0, 255); }

void bit_transfer_signed(i32& a, i32& b) {
    b >>= 1;
    b |= a & 0x80;
    a >>= 1;
    a &= 0x3F;
    if (a & 0x20) a -= 0x40;
}

Rgba8 blue_contract(i32 r, i32 g, i32 b, i32 a) {
    return {(r + b) >> 1, (g + b) >> 1, b, a};
}

void decode_endpoints(u32 cem, const u32* v, Rgba8& e0, Rgba8& e1) {
    const i32 v0 = static_cast<i32>(v[0]);
    const i32 v1 = static_cast<i32>(v[1]);
    const i32 v2 = static_cast<i32>(v[2]);
    const i32 v3 = static_cast<i32>(v[3]);
    const i32 v4 = static_cast<i32>(v[4]);
    const i32 v5 = static_cast<i32>(v[5]);
    const i32 v6 = static_cast<i32>(v[6]);
    const i32 v7 = static_cast<i32>(v[7]);

    switch (cem) {
        case 0:  // LDR Luminance, direct
            e0 = {v0, v0, v0, 255};
            e1 = {v1, v1, v1, 255};
            break;
        case 1: {  // LDR Luminance, base+offset
            const i32 l0 = (v0 >> 2) | (v1 & 0xC0);
            const i32 l1 = std::min(l0 + (v1 & 0x3F), 255);
            e0 = {l0, l0, l0, 255};
            e1 = {l1, l1, l1, 255};
            break;
        }
        case 4:  // LDR Luminance+Alpha, direct
            e0 = {v0, v0, v0, v2};
            e1 = {v1, v1, v1, v3};
            break;
        case 5: {  // LDR Luminance+Alpha, base+offset
            i32 a = v1, b = v0, c = v3, d = v2;
            bit_transfer_signed(a, b);
            bit_transfer_signed(c, d);
            e0 = {b, b, b, d};
            e1 = {clamp255(b + a), clamp255(b + a), clamp255(b + a), clamp255(d + c)};
            break;
        }
        case 6:  // LDR RGB, base+scale
            e0 = {(v0 * v3) >> 8, (v1 * v3) >> 8, (v2 * v3) >> 8, 255};
            e1 = {v0, v1, v2, 255};
            break;
        case 8: {  // LDR RGB, direct
            if (v1 + v3 + v5 >= v0 + v2 + v4) {
                e0 = {v0, v2, v4, 255};
                e1 = {v1, v3, v5, 255};
            } else {
                e0 = blue_contract(v1, v3, v5, 255);
                e1 = blue_contract(v0, v2, v4, 255);
            }
            break;
        }
        case 9: {  // LDR RGB, base+offset
            i32 a = v1, b = v0, c = v3, d = v2, e = v5, f = v4;
            bit_transfer_signed(a, b);
            bit_transfer_signed(c, d);
            bit_transfer_signed(e, f);
            if (a + c + e >= 0) {
                e0 = {b, d, f, 255};
                e1 = {b + a, d + c, f + e, 255};
            } else {
                e0 = blue_contract(b + a, d + c, f + e, 255);
                e1 = blue_contract(b, d, f, 255);
            }
            break;
        }
        case 10:  // LDR RGB base+scale + two A
            e0 = {(v0 * v3) >> 8, (v1 * v3) >> 8, (v2 * v3) >> 8, v4};
            e1 = {v0, v1, v2, v5};
            break;
        case 12: {  // LDR RGBA, direct
            if (v1 + v3 + v5 >= v0 + v2 + v4) {
                e0 = {v0, v2, v4, v6};
                e1 = {v1, v3, v5, v7};
            } else {
                e0 = blue_contract(v1, v3, v5, v7);
                e1 = blue_contract(v0, v2, v4, v6);
            }
            break;
        }
        case 13: {  // LDR RGBA, base+offset
            i32 a = v1, b = v0, c = v3, d = v2, e = v5, f = v4, g = v7, h = v6;
            bit_transfer_signed(a, b);
            bit_transfer_signed(c, d);
            bit_transfer_signed(e, f);
            bit_transfer_signed(g, h);
            if (a + c + e >= 0) {
                e0 = {b, d, f, h};
                e1 = {b + a, d + c, f + e, h + g};
            } else {
                e0 = blue_contract(b + a, d + c, f + e, h + g);
                e1 = blue_contract(b, d, f, h);
            }
            break;
        }
        default:
            // HDR modes (2,3,7,11,14,15) fallback cleanly to white/black
            e0 = {v0, v0, v0, 255};
            e1 = {v1, v1, v1, 255};
            break;
    }
    e0 = {clamp255(e0.r), clamp255(e0.g), clamp255(e0.b), clamp255(e0.a)};
    e1 = {clamp255(e1.r), clamp255(e1.g), clamp255(e1.b), clamp255(e1.a)};
}

void fill_error_block(u32 bw, u32 bh, u8* out) {
    for (u32 i = 0; i < bw * bh; ++i) {
        out[i * 4 + 0] = 255;
        out[i * 4 + 1] = 0;
        out[i * 4 + 2] = 255;
        out[i * 4 + 3] = 255;
    }
}

}  // namespace

void decode_astc_block_2d(const u8 block[16], u32 block_w, u32 block_h, u8* out_rgba) {
    const Bits128 bits = Bits128::from_bytes(block);
    const u32 mode = bits.read(0, 11);

    // 1. Void-extent block (bits[8:0] == 0x1FC)
    if ((mode & 0x1FFu) == 0x1FCu) {
        const u8 r = static_cast<u8>(bits.read(64, 16) >> 8);
        const u8 g = static_cast<u8>(bits.read(80, 16) >> 8);
        const u8 b = static_cast<u8>(bits.read(96, 16) >> 8);
        const u8 a = static_cast<u8>(bits.read(112, 16) >> 8);
        for (u32 i = 0; i < block_w * block_h; ++i) {
            out_rgba[i * 4 + 0] = r;
            out_rgba[i * 4 + 1] = g;
            out_rgba[i * 4 + 2] = b;
            out_rgba[i * 4 + 3] = a;
        }
        return;
    }

    // 2. Decode 2D Block Mode -> weight grid (gw, gh), weight range, dual plane
    if ((mode & 0xFu) == 0u) {
        fill_error_block(block_w, block_h, out_rgba);
        return;
    }
    u32 gw = 0, gh = 0;
    bool dual_plane = ((mode >> 10) & 1u) != 0;
    u32 high_prec = (mode >> 9) & 1u;
    u32 R = 0;

    if ((mode & 3u) != 0u) {
        R = ((mode & 3u) << 1) | ((mode >> 4) & 1u);
        const u32 A = (mode >> 5) & 3u;
        const u32 B = (mode >> 7) & 3u;
        switch ((mode >> 2) & 3u) {
            case 0: gw = B + 4u; gh = A + 2u; break;
            case 1: gw = B + 8u; gh = A + 2u; break;
            case 2: gw = A + 2u; gh = B + 8u; break;
            case 3:
                if ((B & 2u) == 0u) {
                    gw = A + 2u;
                    gh = (B & 1u) + 6u;
                } else {
                    gw = (B & 1u) + 2u;
                    gh = A + 2u;
                }
                break;
        }
    } else {
        R = (((mode >> 2) & 3u) << 1) | ((mode >> 4) & 1u);
        const u32 A = (mode >> 5) & 3u;
        switch ((mode >> 7) & 3u) {
            case 0: gw = 12u; gh = A + 2u; break;
            case 1: gw = A + 2u; gh = 12u; break;
            case 2:
                gw = A + 6u;
                gh = ((mode >> 9) & 3u) + 6u;
                dual_plane = false;
                high_prec = 0;
                break;
            case 3:
                if (A == 0u) { gw = 6u; gh = 10u; }
                else if (A == 1u) { gw = 10u; gh = 6u; }
                else { fill_error_block(block_w, block_h, out_rgba); return; }
                break;
        }
    }

    if (R < 2u || gw > block_w || gh > block_h) {
        fill_error_block(block_w, block_h, out_rgba);
        return;
    }

    const u32 weight_range_idx = (high_prec ? 6u : 0u) + (R - 2u);
    const u32 num_weights = gw * gh * (dual_plane ? 2u : 1u);
    if (num_weights > 64u) {
        fill_error_block(block_w, block_h, out_rgba);
        return;
    }
    const u32 weight_bits = ise_bit_count(num_weights, kIseTable[weight_range_idx]);
    if (weight_bits < 24u || weight_bits > 96u) {
        fill_error_block(block_w, block_h, out_rgba);
        return;
    }

    // 3. Partitions & Color Endpoint Modes (CEM)
    const u32 part_count = bits.read(11, 2) + 1u;
    if (part_count == 4u && dual_plane) {
        fill_error_block(block_w, block_h, out_rgba);
        return;
    }

    u32 part_seed = 0;
    u32 cem[4]{};
    u32 config_bits = 0;
    u32 extra_cem_bits = 0;

    if (part_count == 1u) {
        cem[0] = bits.read(13, 4);
        config_bits = 17u;
    } else {
        part_seed = bits.read(13, 10);
        const u32 cem_field = bits.read(23, 6);
        if ((cem_field & 3u) == 0u) {
            const u32 c = cem_field >> 2;
            for (u32 i = 0; i < part_count; ++i) cem[i] = c;
            config_bits = 29u;
        } else {
            // Multi-CEM: 2 bits base class (cem_field & 3) - 1, plus per-partition 1-bit class + 2-bit submode.
            // Per Khronos ASTC spec C.2.11, extra CEM bits sit immediately below weights; CCS (if dual-plane) sits below extra CEM.
            const u32 base_class = (cem_field & 3u) - 1u;
            extra_cem_bits = 3u * part_count - 4u;
            const u32 extra_pos = 128u - weight_bits - extra_cem_bits;
            const u32 combined = (cem_field >> 2) | (bits.read(extra_pos, extra_cem_bits) << 4);
            u32 c_bits[4]{};
            for (u32 i = 0; i < part_count; ++i) c_bits[i] = (combined >> i) & 1u;
            for (u32 i = 0; i < part_count; ++i) {
                const u32 m = (combined >> (part_count + i * 2u)) & 3u;
                cem[i] = ((base_class + c_bits[i]) << 2) | m;
            }
            config_bits = 29u;
        }
    }

    u32 ccs = 0;  // Dual-plane channel selector (0=R, 1=G, 2=B, 3=A), positioned below weights + extra_cem_bits
    if (dual_plane) {
        ccs = bits.read(128u - weight_bits - extra_cem_bits - 2u, 2u);
    }

    // Total color endpoint integer values needed
    u32 total_color_vals = 0;
    for (u32 i = 0; i < part_count; ++i) {
        total_color_vals += ((cem[i] >> 2) + 1u) * 2u;
    }
    if (total_color_vals > 18u) {
        fill_error_block(block_w, block_h, out_rgba);
        return;
    }

    const u32 overhead = config_bits + weight_bits + extra_cem_bits + (dual_plane ? 2u : 0u);
    if (overhead >= 128u) {
        fill_error_block(block_w, block_h, out_rgba);
        return;
    }
    const u32 avail_color_bits = 128u - overhead;

    // Pick largest color quantization range (indices 4..20) that fits in avail_color_bits
    i32 color_range_idx = -1;
    for (i32 r = 20; r >= 4; --r) {
        if (ise_bit_count(total_color_vals, kIseTable[r]) <= avail_color_bits) {
            color_range_idx = r;
            break;
        }
    }
    if (color_range_idx < 4) {
        fill_error_block(block_w, block_h, out_rgba);
        return;
    }

    // 4. Decode & unquantize color endpoint values
    u32 raw_colors[26]{};
    decode_ise(bits, config_bits, total_color_vals, kIseTable[color_range_idx], raw_colors);
    for (u32 i = 0; i < total_color_vals; ++i) {
        raw_colors[i] = unquantize_color(raw_colors[i], static_cast<u32>(color_range_idx));
    }

    Rgba8 ep0[4]{}, ep1[4]{};
    u32 c_off = 0;
    for (u32 i = 0; i < part_count; ++i) {
        const u32 n = ((cem[i] >> 2) + 1u) * 2u;
        decode_endpoints(cem[i], raw_colors + c_off, ep0[i], ep1[i]);
        c_off += n;
    }

    // 5. Decode & unquantize weight grid (MSB-reversed from bit 127!)
    const Bits128 w_stream = bits.reversed();
    u32 raw_weights[64]{};
    decode_ise(w_stream, 0, num_weights, kIseTable[weight_range_idx], raw_weights);
    for (u32 i = 0; i < num_weights; ++i) {
        raw_weights[i] = unquantize_weight(raw_weights[i], weight_range_idx);
    }

    // 6. Bilinear weight infill & texel interpolation
    const u32 ds = (1024u + block_w / 2u) / (block_w - 1u);
    const u32 dt = (1024u + block_h / 2u) / (block_h - 1u);
    const bool small_block = (block_w * block_h) < 31u;
    const u32 plane_stride = dual_plane ? 2u : 1u;

    for (u32 y = 0; y < block_h; ++y) {
        const u32 ct = dt * y;
        const u32 gt = (ct * (gh - 1u) + 32u) >> 6;
        const u32 jt = gt >> 4;
        const u32 ft = gt & 0xFu;

        for (u32 x = 0; x < block_w; ++x) {
            const u32 cs = ds * x;
            const u32 gs = (cs * (gw - 1u) + 32u) >> 6;
            const u32 js = gs >> 4;
            const u32 fs = gs & 0xFu;

            const u32 w11 = (fs * ft + 8u) >> 4;
            const u32 w10 = ft - w11;
            const u32 w01 = fs - w11;
            const u32 w00 = 16u - fs - ft + w11;

            const u32 v00 = jt * gw + js;
            const u32 v01 = (js + 1u < gw) ? (v00 + 1u) : v00;
            const u32 v10 = (jt + 1u < gh) ? (v00 + gw) : v00;
            const u32 v11 = (jt + 1u < gh && js + 1u < gw) ? (v00 + gw + 1u)
                                                            : ((jt + 1u < gh) ? v10 : v01);

            auto sample_weight = [&](u32 plane) -> u32 {
                const u32 p00 = raw_weights[v00 * plane_stride + plane];
                const u32 p01 = raw_weights[v01 * plane_stride + plane];
                const u32 p10 = raw_weights[v10 * plane_stride + plane];
                const u32 p11 = raw_weights[v11 * plane_stride + plane];
                return (p00 * w00 + p01 * w01 + p10 * w10 + p11 * w11 + 8u) >> 4;
            };

            const u32 w0 = sample_weight(0);
            const u32 w1 = dual_plane ? sample_weight(1) : w0;

            const u32 part = (part_count > 1u) ? select_partition_2d(part_seed, x, y, part_count, small_block) : 0u;
            const Rgba8& c0 = ep0[part];
            const Rgba8& c1 = ep1[part];

            const u32 wr = (dual_plane && ccs == 0u) ? w1 : w0;
            const u32 wg = (dual_plane && ccs == 1u) ? w1 : w0;
            const u32 wb = (dual_plane && ccs == 2u) ? w1 : w0;
            const u32 wa = (dual_plane && ccs == 3u) ? w1 : w0;

            auto lerp8 = [](i32 a, i32 b, u32 w) -> u8 {
                return static_cast<u8>((a * static_cast<i32>(64u - w) + b * static_cast<i32>(w) + 32) >> 6);
            };

            u8* dst = out_rgba + (y * block_w + x) * 4u;
            dst[0] = lerp8(c0.r, c1.r, wr);
            dst[1] = lerp8(c0.g, c1.g, wg);
            dst[2] = lerp8(c0.b, c1.b, wb);
            dst[3] = lerp8(c0.a, c1.a, wa);
        }
    }
}

void decode_astc_image_2d(const u8* src_blocks, std::size_t src_size,
                          u32 width, u32 height, u32 block_w, u32 block_h,
                          u8* dst_rgba) {
    const u32 blocks_x = (width + block_w - 1u) / block_w;
    const u32 blocks_y = (height + block_h - 1u) / block_h;
    std::array<u8, 12 * 12 * 4> block_rgba{};

    for (u32 by = 0; by < blocks_y; ++by) {
        for (u32 bx = 0; bx < blocks_x; ++bx) {
            const std::size_t off = (static_cast<std::size_t>(by) * blocks_x + bx) * 16u;
            if (off + 16u > src_size) {
                fill_error_block(block_w, block_h, block_rgba.data());
            } else {
                decode_astc_block_2d(src_blocks + off, block_w, block_h, block_rgba.data());
            }
            const u32 py0 = by * block_h;
            const u32 px0 = bx * block_w;
            const u32 copy_h = std::min(block_h, height - py0);
            const u32 copy_w = std::min(block_w, width - px0);
            for (u32 y = 0; y < copy_h; ++y) {
                std::memcpy(dst_rgba + (static_cast<std::size_t>(py0 + y) * width + px0) * 4u,
                            block_rgba.data() + static_cast<std::size_t>(y) * block_w * 4u,
                            copy_w * 4u);
            }
        }
    }
}

}  // namespace b2::gfx
