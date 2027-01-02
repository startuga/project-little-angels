#include "aarch64/decode.hpp"
#include "hle/hle_registry.hpp"
#include "hle/range_heap.hpp"
#include "recomp/lifter.hpp"
#include "runtime/recomp_helpers.hpp"

#include <atomic>
#include <chrono>
#include <cmath>
#include <iostream>
#include <limits>
#include <map>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

namespace {

using namespace b2::rt;

int g_failures = 0;

void expect(bool cond, const char* msg) {
    if (!cond) {
        std::cerr << "[FAIL] " << msg << "\n";
        ++g_failures;
    }
}

void test_flags_and_carry() {
    bool n = false, z = false, c = false, v = false;

    // SUBS 5 - 5 = 0 -> Z=1, C=1 (no borrow in ARMv8!), N=0, V=0
    u32 r32 = subs32(5, 5, n, z, c, v);
    expect(r32 == 0 && !n && z && c && !v, "SUBS32 5-5 flags (C=1)");

    // SUBS 3 - 5 = -2 -> N=1, Z=0, C=0 (borrow), V=0, HI=false, LT=true
    r32 = subs32(3, 5, n, z, c, v);
    expect(r32 == 0xFFFFFFFEu && n && !z && !c && !v, "SUBS32 3-5 flags (C=0)");
    expect(!cond_eval(0x8, n, z, c, v) && cond_eval(0xB, n, z, c, v), "SUBS32 HI=0 LT=1");

    // SUBS INT32_MIN - 1 -> signed overflow V=1, positive result N=0, unsigned C=1
    r32 = subs32(0x80000000u, 1u, n, z, c, v);
    expect(r32 == 0x7FFFFFFFu && !n && !z && c && v, "SUBS32 INT_MIN-1 overflow V=1");
    expect(cond_eval(0xB, n, z, c, v), "SUBS32 INT_MIN < 1 (LT=1 since N!=V)");

    // ADDS 0x7FFFFFFF + 1 -> signed overflow V=1, N=1, C=0
    r32 = adds32(0x7FFFFFFFu, 1u, n, z, c, v);
    expect(r32 == 0x80000000u && n && !z && !c && v, "ADDS32 INT_MAX+1 V=1 C=0");

    // ADDS64 0xFFFFFFFFFFFFFFFF + 1 -> Z=1, C=1, V=0
    u64 r64 = adds64(~0ULL, 1ULL, n, z, c, v);
    expect(r64 == 0 && !n && z && c && !v, "ADDS64 wrap Z=1 C=1");

    // SBCS64(10, 10, cin=1) == 0, C=1
    r64 = sbcs64(10, 10, true, n, z, c, v);
    expect(r64 == 0 && z && c && !v, "SBCS64 10-10 with C=1");

    // SBCS64(10, 10, cin=0) == -1, C=0
    r64 = sbcs64(10, 10, false, n, z, c, v);
    expect(r64 == ~0ULL && n && !z && !c && !v, "SBCS64 10-10 with borrow C=0");

    // CCMP when condition fails loads nzcv directly
    n = false; z = false; c = false; v = false;
    ccmp32(1, 2, 0b1010, 0x0 /*EQ fails since z=0*/, false, n, z, c, v);
    expect(n && !z && c && !v, "CCMP fallback nzcv");
}

void test_bitfields_div_mul() {
    b2::u64 wmask = 0, tmask = 0;

    // SXTB X0, W1 = SBFM X0, X1, #0, #7
    expect(b2::a64::decode_bitmask(1, 7, 0, false, 64, wmask, tmask), "SXTB bitmask");
    expect(sbfm64(0x80ULL, 0, 7, wmask, tmask) == 0xFFFFFFFFFFFFFF80ULL, "SBFM SXTB negative");
    expect(sbfm64(0x7FULL, 0, 7, wmask, tmask) == 0x7FULL, "SBFM SXTB positive");

    // ASR X0, X1, #4 = SBFM X0, X1, #4, #63
    expect(b2::a64::decode_bitmask(1, 63, 4, false, 64, wmask, tmask), "ASR bitmask");
    expect(sbfm64(0xFFFFFFFFFFFFFF00ULL, 4, 63, wmask, tmask) == 0xFFFFFFFFFFFFFFF0ULL, "SBFM ASR64");

    // LSL W0, W1, #3 = UBFM W0, W1, #29, #28
    expect(b2::a64::decode_bitmask(0, 28, 29, false, 32, wmask, tmask), "LSL32 bitmask");
    expect(ubfm32(0x12345678u, 29, static_cast<u32>(wmask), static_cast<u32>(tmask)) == (0x12345678u << 3), "UBFM LSL32");

    // BFI W0, W1, #8, #8 = BFM W0, W1, #24, #7
    expect(b2::a64::decode_bitmask(0, 7, 24, false, 32, wmask, tmask), "BFI32 bitmask");
    expect(bfm32(0x11223344u, 0xAAu, 24, static_cast<u32>(wmask), static_cast<u32>(tmask)) == 0x1122AA44u, "BFM BFI32");

    // EXTR (ROR)
    expect(extr32(0x12345678u, 0x12345678u, 8) == 0x78123456u, "EXTR32 ROR8");

    // ARMv8 division edge cases (no traps!)
    expect(udiv32(100, 0) == 0u, "UDIV32 by 0 -> 0");
    expect(sdiv32(0x80000000u, 0xFFFFFFFFu) == 0x80000000u, "SDIV32 INT_MIN/-1 -> INT_MIN");
    expect(sdiv64(0x8000000000000000ULL, ~0ULL) == 0x8000000000000000ULL, "SDIV64 INT64_MIN/-1");

    // SMULH / UMULH
    expect(umulh64(0xFFFFFFFFFFFFFFFFULL, 2ULL) == 1ULL, "UMULH64");
    expect(smulh64(static_cast<u64>(-2LL), 3ULL) == static_cast<u64>(-1LL), "SMULH64 negative");

    // RBIT / REV / CLZ
    expect(rbit32(0x80000001u) == 0x80000001u && rbit32(0x12000000u) == 0x00000048u, "RBIT32");
    expect(rev16_32(0x11223344u) == 0x22114433u, "REV16_32");
    expect(clz32(0u) == 32u && clz32(0x00100000u) == 11u, "CLZ32");
}

void test_fp_and_neon() {
    bool n = false, z = false, c = false, v = false;
    const float qnan = std::numeric_limits<float>::quiet_NaN();

    // FCMP with NaN -> N=0, Z=0, C=1, V=1
    fcmp(qnan, 1.0f, n, z, c, v);
    expect(!n && !z && c && v, "FCMP NaN -> NZCV=0011");

    fcmp(1.0f, 2.0f, n, z, c, v);
    expect(n && !z && !c && !v && cond_eval(0xB, n, z, c, v), "FCMP 1<2 -> LT");

    // ARMv8 saturating FP->int conversions
    expect(fcvt_to_i32(qnan, 0) == 0, "FCVTZS NaN -> 0");
    expect(fcvt_to_i32(1e30, 0) == std::numeric_limits<i32>::max(), "FCVTZS +inf/overflow -> INT32_MAX");
    expect(fcvt_to_i32(-1e30, 0) == std::numeric_limits<i32>::min(), "FCVTZS -inf/underflow -> INT32_MIN");
    expect(fcvt_to_u32(-5.5, 0) == 0u, "FCVTZU negative -> 0");
    expect(fcvt_to_i32(-1.2, 1 /*M/floor*/) == -2, "FCVTMS -1.2 -> -2");
    expect(fcvt_to_i32(1.2, 2 /*P/ceil*/) == 2, "FCVTPS 1.2 -> 2");

    // NEON FMLA by element (4S)
    Vec128 acc{}, a{}, b{};
    for (unsigned i = 0; i < 4; ++i) {
        acc.set_f32(i, 10.0f);
        a.set_f32(i, static_cast<float>(i + 1));
        b.set_f32(i, static_cast<float>(i + 2));
    }
    Vec128 res = simd_fp_elem(acc, a, b, 2, 2 /*b[2]=4.0*/, true, 1 /*FMLA*/);
    expect(res.f32_at(0) == 14.0f && res.f32_at(3) == 26.0f, "SIMD FMLA (elem 4S)");

    // FMLA / FMLS round once: x * x - round(x * x) keeps the bit that a separate multiplication drops
    Vec128 xf{}, rf{}, nf{}, xd{}, rd{}, nd{};
    for (unsigned i = 0; i < 4; ++i) {
        xf.set_f32(i, 1.0f + 0x1p-12f);
        rf.set_f32(i, 1.0f + 0x1p-11f);
        nf.set_f32(i, -(1.0f + 0x1p-11f));
    }
    for (unsigned i = 0; i < 2; ++i) {
        xd.set_f64(i, 1.0 + 0x1p-27);
        rd.set_f64(i, 1.0 + 0x1p-26);
        nd.set_f64(i, -(1.0 + 0x1p-26));
    }
    const Vec128 mla_f = simd_fp_mla(nf, xf, xf, 2, true, false), mls_f = simd_fp_mla(rf, xf, xf, 2, true, true);
    const Vec128 mla_d = simd_fp_mla(nd, xd, xd, 3, true, false), mls_d = simd_fp_mla(rd, xd, xd, 3, true, true);
    const Vec128 el_f = simd_fp_elem(nf, xf, xf, 2, 3, true, 1), es_f = simd_fp_elem(rf, xf, xf, 2, 3, true, 2);
    const Vec128 el_d = simd_fp_elem(nd, xd, xd, 3, 1, true, 1), es_d = simd_fp_elem(rd, xd, xd, 3, 1, true, 2);
    for (unsigned i = 0; i < 4; ++i) {
        expect(mla_f.f32_at(i) == 0x1p-24f && mls_f.f32_at(i) == -0x1p-24f, "SIMD FMLA / FMLS fused (4S)");
        expect(el_f.f32_at(i) == 0x1p-24f && es_f.f32_at(i) == -0x1p-24f, "SIMD FMLA / FMLS (elem) fused (4S)");
    }
    for (unsigned i = 0; i < 2; ++i) {
        expect(mla_d.f64_at(i) == 0x1p-54 && mls_d.f64_at(i) == -0x1p-54, "SIMD FMLA / FMLS fused (2D)");
        expect(el_d.f64_at(i) == 0x1p-54 && es_d.f64_at(i) == -0x1p-54, "SIMD FMLA / FMLS (elem) fused (2D)");
    }

    // NEON ZIP1 / UZP1 / EXT
    Vec128 p0{}, p1{};
    for (unsigned i = 0; i < 4; ++i) { p0.set_u32(i, i); p1.set_u32(i, 10 + i); }
    Vec128 z1 = simd_permute(p0, p1, 2, true, 2 /*ZIP1*/);
    expect(z1.u32_at(0) == 0 && z1.u32_at(1) == 10 && z1.u32_at(2) == 1 && z1.u32_at(3) == 11, "SIMD ZIP1 4S");
    Vec128 ex = simd_ext(p0, p1, 4, true);
    expect(ex.u32_at(0) == 1 && ex.u32_at(1) == 2 && ex.u32_at(2) == 3 && ex.u32_at(3) == 10, "SIMD EXT #4");

    // NEON SQRSHRN (i32 -> i16 saturating rounding shift right)
    Vec128 sr{};
    sr.set_i32(0, 100);          // (100 + 2) >> 2 = 25
    sr.set_i32(1, 0x10000000);   // saturates to 32767
    sr.set_i32(2, -0x10000000);  // saturates to -32768
    sr.set_i32(3, -10);          // (-10 + 2) >> 2 = -2
    // esize=1 (16-bit dst), sh=2 -> immhb = 2*16 - 2 = 30 = 0b011_110 (immh=0b0011? wait: immh=0b0010 for esize=1 -> 16+14=30 -> immh=3? Wait: ebits=16 -> 2*16 - sh = 30 -> immh=30>>3=3(0011) has bit1 set!)
    // Specifically for esize=1 (16-bit), immh in [2..3], sh = 32 - immhb: sh=2 -> immhb = 30 (immh=3, immb=6)
    Vec128 sn = simd_shift_imm(sr, 30u, false, 5u);
    expect(sn.i16_at(0) == 25 && sn.i16_at(1) == 32767 && sn.i16_at(2) == -32768 && sn.i16_at(3) == -2, "SIMD SQRSHRN");

    // Wwise audio PCM sink pattern: FCVTZS V0.4S, V0.4S, #15 followed by in-place SQXTN V0.4H, V0.4S (dst == src!)
    Vec128 pcm{};
    pcm.set_f32(0, 0.5f);
    pcm.set_f32(1, -0.5f);
    pcm.set_f32(2, 1.5f);   // saturates to +32767
    pcm.set_f32(3, -1.5f);  // saturates to -32768
    pcm = simd_shift_imm(pcm, 49u, true, 6u);  // fbits = 64 - 49 = 15
    simd_xtn(pcm, pcm, 1u, false, true);       // in-place aliasing dst == src
    expect(pcm.i16_at(0) == 16384 && pcm.i16_at(1) == -16384 &&
           pcm.i16_at(2) == 32767 && pcm.i16_at(3) == -32768 &&
           pcm.u64_at(1) == 0ULL,
           "SIMD FCVTZS #15 + in-place SQXTN V0.4H, V0.4S");

    // In-place SQXTN2 (part2=true) aliasing dst == src
    Vec128 xtn2{};
    xtn2.set_i32(0, 100);
    xtn2.set_i32(1, -200);
    xtn2.set_i32(2, 50000);   // saturates to 32767
    xtn2.set_i32(3, -50000);  // saturates to -32768
    simd_xtn(xtn2, xtn2, 1u, true, true);
    expect(xtn2.i16_at(4) == 100 && xtn2.i16_at(5) == -200 &&
           xtn2.i16_at(6) == 32767 && xtn2.i16_at(7) == -32768,
           "SIMD in-place SQXTN2 V0.8H, V0.4S");
}

void test_exclusives_llsc() {
    alignas(16) std::vector<u8> mem(4096, 0);
    mem_attach_external(mem.data(), mem.size(), 0);
    CpuContext ctx{};

    // Single-word LDAXR / STLXR success & contention failure
    mem_write<u32>(0x100, 42u);
    const u32 oldv = atomic_ldxr<u32>(ctx, 0x100, true);
    expect(oldv == 42u, "LDAXR reads 42");
    expect(atomic_stxr<u32>(ctx, 0x100, 43u, true) == 0u && mem_read<u32>(0x100) == 43u, "STLXR succeeds");

    // Simulate contention between LDAXR and STLXR
    (void)atomic_ldxr<u32>(ctx, 0x100, true);
    mem_write<u32>(0x100, 99u);
    expect(atomic_stxr<u32>(ctx, 0x100, 44u, true) == 1u && mem_read<u32>(0x100) == 99u, "STLXR detects contention");

    // 128-bit pair LDAXP / STLXP
    mem_write<u64>(0x200, 0x1111ULL);
    mem_write<u64>(0x208, 0x2222ULL);
    u64 lo = 0, hi = 0;
    atomic_ldxp(ctx, 0x200, true, lo, hi);
    expect(lo == 0x1111ULL && hi == 0x2222ULL, "LDAXP64 reads pair");
    expect(atomic_stxp(ctx, 0x200, true, 0x3333ULL, 0x4444ULL) == 0u &&
           mem_read<u64>(0x200) == 0x3333ULL && mem_read<u64>(0x208) == 0x4444ULL,
           "STLXP64 writes pair atomically");

    // Half of the pair changes in between
    for (const u64 half : {0x200ULL, 0x208ULL}) {
        atomic_ldxp(ctx, 0x200, true, lo, hi);
        mem_write<u64>(half, 0x5555ULL);
        expect(atomic_stxp(ctx, 0x200, true, 1, 2) == 1u && mem_read<u64>(half) == 0x5555ULL, "STLXP64 detects contention in each half");
    }
    expect(atomic_stxp(ctx, 0x200, true, 1, 2) == 1u, "STLXP64 needs a LDAXP64 before");

    mem_write<u64>(0x300, 0x2222222211111111ULL);
    atomic_ldxp(ctx, 0x300, false, lo, hi);
    expect(lo == 0x11111111ULL && hi == 0x22222222ULL, "LDAXP32 reads pair");
    expect(atomic_stxp(ctx, 0x300, false, ~0ULL << 32 | 0x33333333u, ~0ULL << 32 | 0x44444444u) == 0u && mem_read<u64>(0x300) == 0x4444444433333333ULL,
           "STLXP32 writes the low half of each register");
    atomic_ldxp(ctx, 0x300, false, lo, hi);
    mem_write<u32>(0x304, 7u);
    expect(atomic_stxp(ctx, 0x300, false, 1, 2) == 1u && mem_read<u32>(0x304) == 7u, "STLXP32 detects contention");
}

// The game keeps its free objects in lists. It takes the first one out with LDXP and STXP, over the start of the list and a count
// of what was taken, and gives one back with LDXR and STXR, over the start alone. None may be lost when threads do both at once.
void test_list_of_free_objects() {
    constexpr u64 kList = 0x100, kFirst = 0x1000, kSize = 64;
    constexpr u32 kObjects = 1000, kTimes = 200000;
    alignas(64) static u8 mem[kFirst + kObjects * kSize]{};
    mem_attach_external(mem, sizeof(mem), 0);
    const auto take = [](CpuContext& ctx) -> u64 {
        for (;;) {
            // The game reads the start before the count. On the console too, that leaves a moment in which another thread can take
            // the first object and give it back unnoticed, which has nothing to do with what is tested here.
            const u64 count = atomic_ldar<u64>(kList + 8), first = atomic_ldar<u64>(kList);
            if (first == 0) return 0;
            const u64 next = atomic_ldar<u64>(first);
            u64 lo = 0, hi = 0;
            atomic_ldxp(ctx, kList, true, lo, hi);
            if (lo == first && hi == count && atomic_stxp(ctx, kList, true, next, count + 1) == 0u) return first;
        }
    };
    const auto give_back = [](CpuContext& ctx, u64 object) {
        for (;;) {
            const u64 first = atomic_ldar<u64>(kList);
            atomic_stlr<u64>(object, first);
            if (atomic_ldxr<u64>(ctx, kList, true) == first && atomic_stxr<u64>(ctx, kList, object, true) == 0u) return;
        }
    };
    CpuContext own{};
    for (u32 i = 0; i < kObjects; ++i) give_back(own, kFirst + i * kSize);
    std::vector<std::thread> threads;
    for (int i = 0; i < 3; ++i) {
        threads.emplace_back([&] {
            CpuContext ctx{};
            for (u32 n = 0; n < kTimes; ++n) {
                if (const u64 object = take(ctx)) give_back(ctx, object);
            }
        });
    }
    for (std::thread& t : threads) t.join();
    u32 left = 0;
    for (u64 object = mem_read<u64>(kList); object != 0 && left <= kObjects; object = mem_read<u64>(object)) ++left;
    expect(left == kObjects, "No free object is lost between LDXP/STXP and LDXR/STXR");
}

// Store-buffering litmus test. Each thread does STLR to its own variable and then LDAR of the other one.
// ARM forbids both loads missing the other store; an x86 plain store followed by a load allows it.
void test_store_release_load_acquire_order() {
    alignas(64) static u8 mem[4096]{};
    mem_attach_external(mem, sizeof(mem), 0);
    constexpr u32 kRounds = 200000;
    constexpr u64 kVar[2] = {0x100, 0x200};
    static std::atomic<u32> ready[2][32]{};  // [i][0] is used; the rest keeps the two counters on separate lines
    std::vector<u32> seen[2] = {std::vector<u32>(kRounds + 1), std::vector<u32>(kRounds + 1)};
    auto body = [&](u32 self) {
        for (u32 round = 1; round <= kRounds; ++round) {
            ready[self][0].store(round);
            while (ready[1 - self][0].load() < round) {}
            atomic_stlr<u32>(kVar[self], round);
            seen[self][round] = atomic_ldar<u32>(kVar[1 - self]);
        }
    };
    std::thread other(body, 1u);
    body(0u);
    other.join();
    u32 reordered = 0;
    for (u32 round = 1; round <= kRounds; ++round) {
        if (seen[0][round] < round && seen[1][round] < round) ++reordered;
    }
    expect(reordered == 0, "LDAR never passes an earlier STLR");
}

void test_reciprocal_estimates() {
    const float inf = std::numeric_limits<float>::infinity();
    const float nan = std::numeric_limits<float>::quiet_NaN();

    // Values from the architecture's estimate tables
    expect(frecpe_arm(1.0f) == 0.998046875f, "FRECPE 1.0");
    expect(frecpe_arm(3.0f) == 0.3330078125f, "FRECPE 3.0");
    expect(frecpe_arm(-2.0f) == -0.4990234375f, "FRECPE -2.0");
    expect(frsqrte_arm(1.0f) == 0.998046875f, "FRSQRTE 1.0");
    expect(frsqrte_arm(2.0f) == 0.705078125f, "FRSQRTE 2.0");
    expect(frsqrte_arm(4.0f) == 0.4990234375f, "FRSQRTE 4.0");

    expect(frecpe_arm(0.0f) == inf && frecpe_arm(-0.0f) == -inf, "FRECPE of zero is infinity");
    expect(frecpe_arm(inf) == 0.0f && std::signbit(frecpe_arm(-inf)), "FRECPE of infinity is zero");
    expect(frsqrte_arm(0.0f) == inf && frsqrte_arm(inf) == 0.0f, "FRSQRTE of zero and infinity");
    expect(std::isnan(frecpe_arm(nan)) && std::isnan(frsqrte_arm(nan)) && std::isnan(frsqrte_arm(-1.0f)), "Estimates of NaN / negative");
    expect(frecps_arm(inf, 0.0f) == 2.0f && frsqrts_arm(inf, 0.0f) == 1.5f, "FRECPS / FRSQRTS infinity * 0");

    // The estimates are good to 8 bits for every exponent, subnormals included
    bool recip_ok = true, sqrt_ok = true;
    for (u32 raw = 0x00200001u; raw < 0x7F800000u; raw += 0x3011u) {
        const float x = std::bit_cast<float>(raw);
        recip_ok &= std::fabs(double(frecpe_arm(x)) * double(x) - 1.0) <= 1.0 / 256;
        sqrt_ok &= std::fabs(double(frsqrte_arm(x)) * std::sqrt(double(x)) - 1.0) <= 1.0 / 256;
    }
    for (u32 raw = 1; raw < 0x00200000u; raw += 0x1Fu) {
        const float x = std::bit_cast<float>(raw);
        sqrt_ok &= std::fabs(double(frsqrte_arm(x)) * std::sqrt(double(x)) - 1.0) <= 1.0 / 256;
    }
    expect(recip_ok, "FRECPE relative error <= 2^-8");
    expect(sqrt_ok, "FRSQRTE relative error <= 2^-8");
    expect(std::fabs(frecpe_arm(3.0) * 3.0 - 1.0) <= 1.0 / 256 && std::fabs(frsqrte_arm(2.0) * std::sqrt(2.0) - 1.0) <= 1.0 / 256,
           "Double-precision estimates");
}

std::string lift_one(b2::u32 raw, b2::u64 pc = 0) {
    b2::NsoModule nso{};
    nso.header.text = {0, 0, 16};
    nso.image.assign(pc + 0x100, 0);
    const b2::u32 insns[2] = {raw, 0xD65F03C0u};
    std::memcpy(nso.image.data() + pc, insns, sizeof(insns));
    b2::analysis::ProgramAnalysis prog{};
    b2::analysis::Function fn{};
    fn.start = pc;
    fn.end = pc + 8;
    std::ostringstream oss;
    b2::recomp::RecompStats stats{};
    b2::recomp::emit_function_cpp(nso, prog, fn, b2::recomp::RecompOptions{}, oss, stats);
    return stats.insns_unsupported == 0 ? oss.str() : std::string();
}

// The game's quaternion slerp takes 1/x and 1/sqrt(x) this way. When FRECPE was decoded as SCVTF the
// interpolated rotations overflowed to NaN and the whole opening scene lost its camera.
void test_reciprocal_estimate_lifting() {
    expect(lift_one(0x4ea1d820u).find("ctx.v[0] = simd_fp_unary(ctx.v[1], 2u, true, 5u);") != std::string::npos, "Lift FRECPE");
    expect(lift_one(0x6ea1d820u).find("ctx.v[0] = simd_fp_unary(ctx.v[1], 2u, true, 6u);") != std::string::npos, "Lift FRSQRTE");
    expect(lift_one(0x4e21d820u).find("ctx.v[0] = simd_fp_unary(ctx.v[1], 2u, true, 3u);") != std::string::npos, "Lift SCVTF");
    expect(lift_one(0x6e21d820u).find("ctx.v[0] = simd_fp_unary(ctx.v[1], 2u, true, 4u);") != std::string::npos, "Lift UCVTF");

    Vec128 x{};
    x.set_f32(0, 0.75f);
    x.set_f32(1, 1.0f);
    x.set_f32(2, 1234.5f);
    x.set_f32(3, 0.0f);
    Vec128 r = simd_fp_unary(x, 2, true, 5);
    for (int i = 0; i < 2; ++i) r = simd_fp_bin(r, simd_fp_bin(r, x, 2, true, 7), 2, true, 2);
    expect(std::fabs(r.f32_at(0) * 0.75f - 1.0f) < 1e-6f && std::fabs(r.f32_at(1) - 1.0f) < 1e-6f &&
           std::fabs(r.f32_at(2) * 1234.5f - 1.0f) < 1e-6f, "FRECPE + 2x FRECPS converges to 1/x");
    expect(std::isinf(r.f32_at(3)), "FRECPE + 2x FRECPS of zero stays infinite");
}

// The changes to the game only go where the expected instruction is
void test_game_patches() {
    const std::string loop = lift_one(0xb7280168u, 0x99146c);  // TBNZ x8, #37
    expect(loop.find("!scenes_at_60()) goto L_991498;") != std::string::npos && loop.find("dispatch_indirect") == std::string::npos,
           "A change takes the place of the instruction");
    const std::string step = lift_one(0x11000500u, 0x7b47d0);  // ADD w0, w8, #1
    const auto add = step.find("0x1u"), patch = step.find("scene_base_step");
    expect(add != std::string::npos && patch != std::string::npos && add < patch, "A change goes after the instruction");
    expect(lift_one(0x4ea41c85u, 0xdb6310).find("camera_angle(ctx.x[19]") != std::string::npos &&
           lift_one(0x1e2c1001u, 0xdb61f8).find("seen_angle") != std::string::npos &&
           lift_one(0xbd405a60u, 0xe47ef0).find("seen_angle") != std::string::npos, "The field of view reaches its three places");
    expect(lift_one(0x4ea41c85u, 0xdb6310).find("picture_shape") != std::string::npos &&
           lift_one(0xbd406261u, 0xdb6218).find("picture_shape") != std::string::npos &&
           lift_one(0xbd405e60u, 0xe47f08).find("picture_shape") != std::string::npos, "The shape of the picture too");
    const std::string mark = lift_one(0x97f5f931u, 0xb9f224);  // BL
    expect(mark.find("91d6e8") < mark.find("picture_to_interface"), "A mark is moved after the call that finds its place");
    expect(lift_one(0xa9437bfdu, 0x907cdc).find("keep_in_picture(ctx.x[19])") != std::string::npos &&
           lift_one(0x6d4223e9u, 0xe597bc).find("keep_in_picture(ctx.x[19])") != std::string::npos, "The two kinds of effects");
    expect(lift_one(0xbd02a260u, 0x962798).find("object_reach") != std::string::npos &&
           lift_one(0xbd429e61u, 0x9627b4).find("object_reach") != std::string::npos, "The two limits of the objects");
    const std::string zones = lift_one(0x29432ac8u, 0x988344);  // LDP w8, w10
    expect(zones.find("ctx.x[10] = t1") < zones.find("shadow_reach(ctx.x[22], 0)") && zones.find("shadow_reach(ctx.x[22], 1)") != std::string::npos,
           "The ends of the shadows are changed after they are read");
    expect(lift_one(0xbd400901u, 0x96458c).find("small_shadow_reach") != std::string::npos &&
           lift_one(0xbd401661u, 0x9873b4).find("sun_place(ctx.x[19]") != std::string::npos &&
           lift_one(0xbd4016c1u, 0x988540).find("sun_place(ctx.x[22]") != std::string::npos, "What depends on the end of the shadows too");
    const std::string outside = lift_one(0x1a9f17e0u, 0xb51474);  // CSET w0, eq
    expect(outside.find("cond_eval") < outside.find("shadow_from_outside(u32(ctx.x[0]))") && outside.find("shadow_from_outside") != std::string::npos,
           "Whether an object has a shadow is changed after the game decides it");
    for (const auto& [pc, insn] : {std::pair(0x985ac8u, 0xb9001c08u), {0x985afcu, 0x2d028400u}, {0x986518u, 0xb9001c08u}, {0x98654cu, 0x2d028400u}, {0x988f50u, 0xb9001e8au}}) {
        const std::string edges = lift_one(insn, pc);
        expect(edges.rfind("mem_write") < edges.find("shadow_edges") && edges.find("shadow_edges") != std::string::npos, "The soft edge is changed after it is written");
    }
    for (const u32 pc : {0x9880dcu, 0x9881d8u}) {
        const std::string margins = lift_one(0xb9000c08u, pc);
        expect(margins.rfind("mem_write") < margins.find("shadow_margins") && margins.find("shadow_margins") != std::string::npos, "The margins too");
    }
    for (const u32 pc : {0x93c27cu, 0x9492d0u}) {
        expect(lift_one(0xf9400008u, pc).find("turn_with_mouse(ctx.x[19], u32(ctx.x[1]) != 0, u32(ctx.x[2]) != 0)") != std::string::npos, "The mouse turns the camera");
    }
    expect(lift_one(0xf00059e8u, 0x9238e4).find("follow_mouse(ctx.x[19])") != std::string::npos, "And the camera follows it at once");
    for (const auto& [pc, insn, text] : {std::tuple(0xb9f828u, 0xaa0003f3u, "layout_starts()"), {0xba046cu, 0x9104c3ffu, "layout_ends()"},
                                         {0xbd151cu, 0xf9001660u, "sign_of_text(ctx.x[19], ctx.x[24], u32(ctx.x[20]))"}, {0xbd1eacu, 0xb9404c0au, "cut_of_piece(ctx.x[9], ctx.x[10])"},
                                         {0xbd20d4u, 0x320003e8u, "piece_has_cut(ctx.x[0])"}, {0xbd5d00u, 0xd103c3a1u, "place_of_character(ctx.x[1], ctx.x[0], "}}) {
        const std::string lifted = lift_one(insn, pc);
        expect(lifted.find(text) != std::string::npos && lifted.find(text) > lifted.find("ctx.x["), "The buttons of the texts and of the screens");
    }
    expect(lift_one(0x11000900u, 0x7b47d0).find("scene_") == std::string::npos, "Another instruction there stays as it is");
    expect(lift_one(0x11000500u, 0x7b47d4).find("scene_") == std::string::npos, "The same instruction elsewhere stays as it is");
}

// The flag for "a scene is running" is also on during recorded movies, which stay at 30
void test_scenes_at_60() {
    expect(mem_reserve_arena(0x2000000) && mem_commit_range(0x1866000, 0xb000), "Memory for the variables of the game");
    const u64 old_base = std::exchange(g_image_base, 0);
    constexpr u64 kFlags = 0x1870000, kMovie = 0x1870100, kClock = 0x1870200;
    mem_write<u64>(0x18668e0, kFlags);
    mem_write<u64>(0x18694b0, kMovie);
    mem_write<u64>(0x1867708, kClock);
    mem_write<float>(kClock + 0xc8, 1.0f);
    const auto state = [](bool chosen, bool scene, bool movie) {
        g_game_options.scenes_60fps = chosen;
        mem_write<u64>(kFlags, scene ? u64{1} << 37 : ~(u64{1} << 37));
        mem_write<u32>(kMovie, movie ? 1 : 0);
        return scenes_at_60();
    };
    expect(!state(false, true, false) && scene_base_step(2) == 2 && scene_step(2.0f) == 2.0f, "Original: scenes at 30");
    expect(!state(true, false, false) && scene_base_step(1) == 1, "Outside of the scenes nothing changes");
    expect(!state(true, true, true) && scene_base_step(2) == 2, "Recorded movies stay at 30");
    expect(state(true, true, false) && scene_base_step(2) == 1 && scene_step(2.0f) == 1.0f, "Scenes at 60");
    mem_write<float>(kClock + 0xc8, 2.0f);
    expect(scene_base_step(2) == 2 && scene_step(2.0f) == 2.0f, "A computer that only reaches 30 gets the original steps");

    // Moves the scene for each time in sixtieths, and returns how far it went
    const auto moved = [](std::initializer_list<float> times, int repeat = 1) {
        double sum = 0;
        for (int i = 0; i < repeat; ++i) {
            for (const float t : times) {
                mem_write<float>(kClock + 0xc8, 7.0f);
                mem_write<float>(kClock + 0xe0, t / 60.0f);
                keep_scene_time();
                sum += mem_read<float>(kClock + 0xc8);
            }
        }
        return sum;
    };
    const auto near = [](double a, double b) { return std::abs(a - b) < 0.01; };
    mem_write<float>(kClock + 0xdc, 60.0f);
    state(false, true, false);
    expect(moved({1.2f}) == 7.0, "Original: the step stays as the game measured it");
    state(true, false, false);
    expect(moved({1.2f}) == 7.0, "The same outside of the scenes");
    state(true, true, false);
    expect(moved({40.0f}) == 7.0, "And in the first step of a scene, which counts what was before it");
    expect(near(moved({1.1f}), 1.1) && near(moved({0.9f}), 1.0) && near(moved({1.1f, 0.9f}, 5000), 10000.0), "Early and late steps together last what they took");
    expect(near(moved({4.0f / 3.0f}, 300), 400.0 - 0.1), "At 45 pictures the scene keeps its speed");
    expect(near(moved({6.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f}), 11.0), "It makes up for a late picture");
    expect(near(moved({60.0f}), 2.0) && near(moved({1.0f}, 100), 115.0), "But not for a long stop");
    moved({0.1f}, 1000);
    expect(near(moved({2.0f}, 100), 197.0), "Nor does it wait for long when it is ahead");
    state(true, false, false);
    moved({1.0f});
    g_game_options = {};
    g_image_base = old_base;
    mem_release_arena();
}

// What the game has in its memory for its buttons: the list of cuts, texts and pieces of screens
void test_button_signs() {
    expect(mem_reserve_arena(0x2000000) && mem_commit_range(0x1000000, 0x10000), "Memory for the signs");
    constexpr u64 kList = 0x1000000, kPicture = 0x1004000, kHolder = 0x1004100, kTexture = 0x1234560, kText = 0x1004200, kLine = 0x1004300, kWords = 0x1004400,
                  kCharacter = 0x1004800, kPiece = 0x1004900, kEntries = 0x20;
    const auto number = [](std::string name) {  // As the game does it
        u32 crc = ~0u;
        for (const char c : name) {
            crc ^= static_cast<u8>(c);
            for (int i = 0; i < 8; ++i) crc = crc >> 1 ^ (crc & 1 ? 0xEDB88320 : 0);
        }
        return ~crc & 0x7fffffff;
    };
    u32 count = 0;
    const auto add = [&](const std::string& name, float x, float y, float w, float h) {
        const u64 entry = kList + kEntries + 0x60 * count++;
        mem_write<u32>(entry + 0x40, number(name));
        mem_write<u32>(entry + 0x44, number("core_sys_btn"));
        const float place[] = {x, y, w, h};
        for (int i = 0; i < 4; ++i) mem_write<float>(entry + 0x48 + 4 * i, place[i]);
        mem_write<u32>(kList + 4, count);
    };
    mem_write<u32>(kList + 8, kEntries);
    // The game has 022 in another picture, and 025 and 026 are not buttons
    for (const char* n : {"001", "002", "003", "004", "005", "006", "007", "008", "009", "010", "011", "012", "013", "014", "015", "016", "017", "018", "019", "020",
                          "021", "023", "024", "027", "028"}) {
        add(std::string("btn_") + n, static_cast<float>(count % 6 * 40), static_cast<float>(count / 6 * 40), count < 4 ? 32.0f : 37.0f, count < 4 ? 32.0f : 37.0f);
    }
    const auto places = places_of_signs(kList);
    expect(places.has_value(), "All the signs are in the list, and there is room for the new ones");
    if (!places) return;
    bool apart = true;
    for (u32 i = 0; i < kButtonSigns; ++i) {
        const SignPlace& a = (*places)[i];
        apart &= a.w != 0 && a.x + a.w <= kButtonPictureSize && a.y + a.h <= kButtonPictureSize;
        for (u32 j = 0; j < i; ++j) {
            const SignPlace& b = (*places)[j];
            apart &= a.x >= b.x + b.w || b.x >= a.x + a.w || a.y >= b.y + b.h || b.y >= a.y + a.h;
        }
    }
    expect(apart, "Each one has a place of its own");
    const auto place = [&](ButtonSign s) { return (*places)[static_cast<u32>(s)]; };
    expect(place(ButtonSign::A) == SignPlace{40, 0, 32, 32} && place(ButtonSign::FightA).w == 32, "The new ones are as large as the ones they come from");
    add("icon_large", 0, 168, 256, 88);
    expect(!places_of_signs(kList), "Nothing changes when the new ones do not fit");
    mem_write<u32>(kList + 4, 24);
    expect(!places_of_signs(kList), "Nor when the game does not have one of the signs");
    mem_write<u32>(kList + 4, 25);

    mem_write<u32>(kPicture + 0x64, number("core_sys_btn"));
    mem_write<u64>(kPicture + 0x18, kHolder);
    mem_write<u64>(kHolder + 8, kTexture);
    // A line of a text: letters, and signs as 0x8003
    const auto sign_at = [&](std::vector<u16> line, u32 letter, u32 code) {
        for (std::size_t i = 0; i < line.size(); ++i) mem_write<u16>(kWords + 4 * i, line[i]);
        mem_write<u64>(kText + 8, kWords);
        mem_write<u32>(kLine - 0x14, 0);
        mem_write<u64>(kCharacter + 0x28, kPicture);
        for (int i = 0; i < 4; ++i) mem_write<float>(kCharacter + 0xc + 4 * i, -1);
        place_of_character(kCharacter, kText, kLine, kWords + 4 * letter);
        sign_of_text(kCharacter, kList, code);
        const float x = mem_read<float>(kCharacter + 0xc), y = mem_read<float>(kCharacter + 0x10);
        return std::pair(x, y);
    };
    const auto in_picture = [&](ButtonSign s) { return std::pair(static_cast<float>(place(s).x) / 256, static_cast<float>(place(s).y) / 256); };
    constexpr std::pair kSame{-1.0f, -1.0f};
    set_new_signs_drawn(true);
    expect(sign_at({0x8003, 'O', 'K', 0x8000}, 0, 0) == kSame && button_picture().texture == 0, "Without the option the texts stay");
    g_game_options.other_buttons = true;
    expect(sign_at({0x8003, 'O', 'K', 0x8000}, 0, 0) == kSame, "What a button does in a menu");
    expect(button_picture().texture == kTexture && button_picture().places == *places, "The graphics get to know the picture");
    expect(sign_at({'A', 0x8003, 0x8000}, 1, 3) == in_picture(ButtonSign::FightA), "A button in a sentence is one of the fight");
    expect(sign_at({0x8003, '+', 0x8003, 0x8000}, 0, 5) == in_picture(ButtonSign::FightX), "And so are two in a line");
    expect(sign_at({'A', 0x8003, 0x8000}, 1, 4) == kSame && sign_at({'A', 0x8003, 0x8000}, 1, 0x72) == kSame, "The others are the same in a menu");
    set_new_signs_drawn(false);
    expect(sign_at({'A', 0x8003, 0x8000}, 1, 3) == kSame, "Not before the graphics have them");
    set_new_signs_drawn(true);

    // The game looks for the cut of a piece, and has found it
    const auto piece = [&](const char* picture, const char* name) {
        u64 number_of_picture = number(picture), cut = number(name);
        mem_write<u32>(kPiece + 0x4c, static_cast<u32>(cut));
        mem_write<u8>(kPiece + 0x2c, 1);
        cut_of_piece(number_of_picture, cut);
        mem_write<u64>(kPiece + 0x58, kList);
        mem_write<u64>(kPiece + 0x70, number_of_picture == number("core_sys_btn") ? kPicture : 0);
        for (int i = 0; i < 4; ++i) mem_write<float>(kPiece + 0x78 + 4 * i, -1);
        piece_has_cut(kPiece);
        return std::pair(mem_read<float>(kPiece + 0x78) / 256, mem_read<float>(kPiece + 0x7c) / 256);
    };
    constexpr std::pair kSamePiece{-1.0f / 256, -1.0f / 256};
    layout_starts();
    expect(piece("core_sys_btn", "btn_002") == kSamePiece, "A button on a screen stays where it is");
    expect(piece("hud1_main", "hud1_actbutton_zr") == in_picture(ButtonSign::ZR) && mem_read<u8>(kPiece + 0x2c) == 0 && mem_read<float>(kPiece + 8) == 50,
           "A large one of a fight comes from the same picture, with its size");
    expect(piece("tutorial_btn", "btn_029") == in_picture(ButtonSign::LeftStickUp) && mem_read<float>(kPiece + 8) == 38, "And the tilted stick");
    expect(piece("sub_main", "sub_parts_02_r") == in_picture(ButtonSign::R) && mem_read<float>(kPiece + 8) == 50, "And what turns the pages of the book");
    expect(piece("hud1_main", "hud1_life") == kSamePiece && mem_read<u8>(kPiece + 0x2c) == 1, "The rest of the interface does not change");
    layout_starts();
    piece("option_main", "pad_01");
    layout_ends();
    layout_starts();
    expect(piece("core_sys_btn", "btn_002") == in_picture(ButtonSign::FightA) && piece("core_sys_btn", "btn_003") == kSamePiece, "The screen of the controls explains the fight");
    layout_ends();
    layout_ends();
    layout_starts();
    expect(piece("core_sys_btn", "btn_002") == kSamePiece, "The next screen does not");
    layout_ends();
    // The option changes while the screen is there. The game looks for the cut again, here with a function that does what it does.
    static constexpr u64 kFindCut = 0xbd1e88, kOtherList = 0x1005000, kOtherPicture = 0x1005100;
    static u32 looks = 0;
    static const u32 kButtons = number("core_sys_btn");
    const auto find_cut = [](CpuContext& ctx) {
        const u64 at = ctx.x[0];
        u64 its_picture = mem_read<u32>(at + 0x48), cut = mem_read<u32>(at + 0x4c);
        ++looks;
        cut_of_piece(its_picture, cut);
        const bool buttons = its_picture == kButtons;
        mem_write<u64>(at + 0x58, buttons ? kList : kOtherList);
        mem_write<u64>(at + 0x70, buttons ? kPicture : kOtherPicture);
        for (int i = 0; i < 4; ++i) mem_write<float>(at + 0x78 + 4 * i, -1);
        piece_has_cut(at);
    };
    dispatch_register_dynamic(g_image_base + kFindCut, find_cut);
    g_game_options.other_buttons = false;
    g_game_options.follow_buttons = true;
    expect(!signs_are_old(), "Nothing to look for before the option changes");
    const auto new_piece = [&](u64 at, const char* picture, const char* name) {
        mem_write<u32>(at + 0x48, number(picture));
        mem_write<u32>(at + 0x4c, number(name));
        mem_write<u8>(at + 0x2c, 1);
        mem_write<float>(at + 8, 12);
        mem_write<float>(at + 0xc, 34);
        CpuContext ctx{};
        ctx.x[0] = at;
        find_cut(ctx);
    };
    const auto place_of = [](u64 at) { return std::pair(mem_read<float>(at + 0x78) / 256, mem_read<float>(at + 0x7c) / 256); };
    const auto is_as_made = [&](u64 at) {
        return place_of(at) == kSamePiece && mem_read<u8>(at + 0x2c) == 1 && mem_read<float>(at + 8) == 12 && mem_read<float>(at + 0xc) == 34;
    };
    constexpr u64 kLarge = 0x1006000, kPad = 0x1006100, kInPad = 0x1006200, kInMenu = 0x1006300, kGone = 0x1006400, kLife = 0x1006500;
    layout_starts();
    new_piece(kInMenu, "core_sys_btn", "btn_002");
    new_piece(kLarge, "hud1_main", "hud1_actbutton_zr");
    new_piece(kGone, "hud1_main", "hud1_actbutton_l");
    new_piece(kLife, "hud1_main", "hud1_life");
    layout_ends();
    layout_starts();
    new_piece(kPad, "option_main", "pad_01");
    new_piece(kInPad, "core_sys_btn", "btn_002");
    layout_ends();
    expect(is_as_made(kLarge) && is_as_made(kInPad) && mem_read<u64>(kLarge + 0x70) == kOtherPicture && button_picture().texture == kTexture,
           "With the buttons of the Switch nothing changes, but it is known where they are");
    mem_write<u64>(kGone + 0x58, 0x1234);  // The game has something else there now
    for (int round = 0; round < 2; ++round) {
        g_game_options.other_buttons = true;
        expect(signs_are_old(), "The screens still have the old buttons");
        looks = 0;
        find_signs_again();
        expect(!signs_are_old() && looks == 3, "Only those with a button look again");
        expect(place_of(kLarge) == in_picture(ButtonSign::ZR) && mem_read<u8>(kLarge + 0x2c) == 0 && mem_read<float>(kLarge + 8) == 50, "The large one gets the new button");
        expect(place_of(kInPad) == in_picture(ButtonSign::FightA) && place_of(kInMenu) == kSamePiece, "And the one of the controls, but not that of a menu");
        expect(mem_read<u64>(kGone + 0x58) == 0x1234 && place_of(kLife) == kSamePiece, "What is gone stays as it is");
        CpuContext again{};
        again.x[0] = kLarge;
        find_cut(again);  // The game does it once more by itself
        g_game_options.other_buttons = false;
        expect(signs_are_old(), "Back to those of the Switch");
        find_signs_again();
        expect(is_as_made(kLarge) && is_as_made(kInPad) && is_as_made(kInMenu) && mem_read<u64>(kLarge + 0x70) == kOtherPicture, "All is as the game made it");
    }
    forget_button_picture(kTexture);
    expect(button_picture().texture == 0, "The game gave up the picture");
    set_new_signs_drawn(false);
    g_game_options = {};
    mem_release_arena();
}

void test_mouse_turns_camera() {
    expect(mem_reserve_arena(0x2000000) && mem_commit_range(0x1866000, 0xb000), "Memory for a camera");
    const u64 old_base = std::exchange(g_image_base, 0);
    constexpr u64 kFlags = 0x1870000, kCamera = 0x186e000;
    constexpr float kDegree = 0.01745329252f;
    float angle = 50.0f * kDegree;
    u32 stick_off = 0;
    // What the camera turns, in degrees up and to the right, if the stick alone would turn it 1 and 2
    const auto turned = [&](MouseTurn mouse, bool up_and_down = true, bool sideways = true) {
        mem_write<float>(kCamera + 0x94, angle);
        mem_write<float>(kCamera + 0xd70, up_and_down ? -1 * kDegree : 0);
        mem_write<float>(kCamera + 0xd74, sideways ? 2 * kDegree : 0);
        mem_write<u32>(kCamera + 0xf34, stick_off);
        mem_write<u32>(kCamera + 0xd5c, 0);
        mem_write<u32>(kCamera + 0xd68, 0);
        g_mouse_turn = mouse;
        turn_with_mouse(kCamera, up_and_down, sideways);
        return std::pair(-mem_read<float>(kCamera + 0xd70) / kDegree, mem_read<float>(kCamera + 0xd74) / kDegree);
    };
    const auto close = [](std::pair<float, float> got, float up, float right) {
        return std::fabs(got.first - up) < 0.001f && std::fabs(got.second - right) < 0.001f;
    };
    const auto noticed = [] { return mem_read<u32>(kCamera + 0xd5c) == 1 && mem_read<u32>(kCamera + 0xd68) == 1; };
    expect(close(turned({}), 1, 2) && !noticed(), "Without a mouse the stick turns the camera as always");
    expect(close(turned({.yaw = 30, .pitch = -0.1f, .on_stick = true}), -0.1f, 30) && noticed(), "The mouse has no slowest nor fastest movement");
    expect(close(turned({.yaw = 30, .pitch = -5}), -4, 32), "And adds to a stick that is in use");
    expect(close(turned({.yaw = 30, .pitch = 5, .on_stick = true}, false), 0, 30), "A place where the camera only turns sideways");
    expect(close(turned({.yaw = 30, .pitch = 5, .on_stick = true}, true, false), 5, 0), "Or only up and down");
    angle = 30.0f * kDegree;
    expect(close(turned({.yaw = 30, .pitch = 10, .on_stick = true}), 3, 9), "Slower where the picture is enlarged");
    stick_off = 1;
    expect(close(turned({.yaw = 30, .pitch = 10, .on_stick = true}), 1, 2) && !noticed(), "Not when the game holds the camera");

    // A camera that is on its way, 4 metres from what it looks at: from where it was in the last step to where it has to be
    stick_off = 0;
    angle = 50.0f * kDegree;
    const auto put = [](u64 place, float yaw, float pitch, float distance) {  // What it looks at is 0x10 bytes after it
        const float target[3] = {100, 20, -30};
        const float d[3] = {std::cos(pitch * kDegree) * std::sin(yaw * kDegree), std::sin(pitch * kDegree), std::cos(pitch * kDegree) * std::cos(yaw * kDegree)};
        for (int i = 0; i < 3; ++i) {
            mem_write<float>(kCamera + place + 4 * i, target[i] + distance * d[i]);
            mem_write<float>(kCamera + place + 0x10 + 4 * i, target[i]);
        }
    };
    const auto now_at = [&](float yaw, float pitch) {
        float got[3], wanted[3];
        for (int i = 0; i < 3; ++i) got[i] = mem_read<float>(kCamera + 0x4f0 + 4 * i);
        put(0x4f0, yaw, pitch, 4);
        for (int i = 0; i < 3; ++i) wanted[i] = mem_read<float>(kCamera + 0x4f0 + 4 * i);
        return std::fabs(got[0] - wanted[0]) + std::fabs(got[1] - wanted[1]) + std::fabs(got[2] - wanted[2]) < 0.001f;
    };
    const auto step = [&](float yaw, float pitch, MouseTurn mouse) {  // The game turns what it wants from (170, 10) to there
        put(0xac0, 170, 10, 5);
        put(0x590, yaw, pitch, 5);
        put(0x4f0, 160, 5, 4);
        turned(mouse);
        follow_mouse(kCamera);
    };
    step(-160, 0, {.yaw = -30, .pitch = 10, .on_stick = true});
    expect(now_at(-170, -5), "What the mouse turned is there at once, and the rest of the way stays as it was");
    follow_mouse(kCamera);
    expect(now_at(-170, -5), "Only once");
    step(-150, 10, {.yaw = -30, .pitch = 10, .on_stick = true});
    expect(now_at(-170, 5), "Not past a limit, and what else turns the camera takes its time");
    step(-160, 0, {});
    expect(now_at(160, 5), "Without a mouse nothing changes");

    mem_write<u64>(0x18668e0, kFlags);
    const auto menu = [](u64 first, u64 second) {
        mem_write<u64>(kFlags, first);
        mem_write<u64>(kFlags + 8, second);
        return menu_waiting();
    };
    constexpr u64 kWaiting = u64{1} << 29;
    expect(menu(u64{1} << 9, kWaiting) && menu(u64{1} << 58, kWaiting) && menu(u64{1} << 4, ~u64{0}), "Menus that can be used");
    expect(!menu(u64{1} << 9, 0) && !menu(0, kWaiting) && !menu(u64{1} << 37, kWaiting), "Fights, scenes and menus that are opening");
    g_mouse_turn = {};
    g_image_base = old_base;
    mem_release_arena();
}

void test_distances() {
    expect(mem_reserve_arena(0x10000) && mem_commit_range(0x1000, 0x1000), "Memory for the shadows of a place");
    const auto place = [](float near_end, float end, float next) {
        mem_write<float>(0x1018, near_end);
        mem_write<float>(0x101c, end);
        mem_write<float>(0x1020, next);
    };
    place(10, 40.1f, 200);
    expect(shadow_reach(0x1000, 0) == 10 && shadow_reach(0x1000, 1) == 40.1f && sun_place(0x1000, -30.2f) == -30.2f && small_shadow_reach(40.1f) == 40.1f && object_reach(13.7f) == 13.7f,
           "Original: nothing changes, bit by bit");
    // What two values for the shaders become. The first zone and the second one start with 1 and 2.
    const auto changed = [](void (*change)(u64, u64)) {
        mem_write<float>(0x1100, 1);
        mem_write<float>(0x1104, 2);
        change(0x1000, 0x1100);
        return std::pair(mem_read<float>(0x1100), mem_read<float>(0x1104));
    };
    const auto close = [](std::pair<float, float> got, float first, float second) {
        return std::fabs(got.first - first) < 0.001f && std::fabs(got.second - second) < 0.001f;
    };
    g_game_options.shadow_resolution = 8.0f;
    expect(changed(shadow_edges) == std::pair(1.0f, 2.0f) && changed(shadow_margins) == std::pair(1.0f, 2.0f), "Nor with larger shadows alone");
    g_game_options.shadow_resolution = 1.0f;
    g_game_options.shadow_distance = 4.0f;
    g_game_options.object_distance = 8.0f;
    place(10, 40, 200);
    mem_write<float>(0x1014, -30);
    expect(shadow_reach(0x1000, 1) == 160 && sun_place(0x1000, -30) == -150 && small_shadow_reach(40) == 160, "The sun goes as far back as the shadows grow");
    expect(shadow_reach(0x1000, 0) == 10 && close(changed(shadow_edges), 1, 2), "Without larger shadows the first zone stays and the edges cannot be narrower");
    g_game_options.shadow_resolution = 4.0f;
    expect(shadow_reach(0x1000, 0) == 20 && close(changed(shadow_edges), 0.5f, 0.5f), "With them the edges stay as wide on the ground");
    expect(close(changed(shadow_margins), 74.0f / 328, 2 * 116.0f / 524), "And the shadows start as near to what makes them");
    g_game_options.shadow_resolution = 8.0f;
    expect(shadow_reach(0x1000, 0) == 40, "The first zone never grows more than the second one");
    expect(shadow_from_outside(0) == 0 && shadow_from_outside(1) == 1, "Original: no shadow when the camera is out of the area of the object");
    g_game_options.steady_shadows = true;
    expect(shadow_from_outside(0) == 1 && shadow_from_outside(1) == 1, "Off: always a shadow");
    g_game_options.steady_shadows = false;
    place(4, 35, 60);
    expect(shadow_reach(0x1000, 1) == 60 && shadow_reach(0x1000, 0) < 7 && sun_place(0x1000, -150) == -175, "Not past the next zone");
    place(4, 35, 0);
    expect(shadow_reach(0x1000, 1) == 35 && shadow_reach(0x1000, 0) == 4, "Never less than the original");
    place(0, 0, 0);
    expect(shadow_reach(0x1000, 0) == 0 && shadow_reach(0x1000, 1) == 0 && close(changed(shadow_edges), 1, 2), "A place without shadows");
    expect(object_reach(13) == 104 && object_reach(0) == 0, "An object without a limit stays without it");
    g_game_options = {};
    mem_release_arena();
}

void test_wider_picture() {
    expect(mem_reserve_arena(0x10000) && mem_commit_range(0x1000, 0x1000), "Memory for a point");
    const auto mark_at = [](float x, float w) {
        mem_write<float>(0x1000, x);
        mem_write<float>(0x100c, w);
        picture_to_interface(0x1000);
        return mem_read<float>(0x1000);
    };
    const float screen = 1280.0f / 720.0f;
    expect(picture_shape(screen) == screen && picture_shape(1) == 1 && mark_at(900.1f, 5) == 900.1f, "Original: nothing changes, bit by bit");
    g_game_options.wider = 1.5f;
    expect(picture_shape(screen) == screen * 1.5f && picture_shape(1) == 1, "Round lights stay round");
    expect(mark_at(640, 5) == 640 && mark_at(740, 5) == 790 && mark_at(0, 5) == -320, "Marks stay over what they follow");
    expect(mark_at(0, -0.1f) == 0, "Behind the camera nothing changes");
    g_game_options = {};
    mem_release_arena();
}

// A larger field of view only while playing. It changes at once with a cut and little by little without one.
void test_field_of_view() {
    expect(mem_reserve_arena(0x2000000) && mem_commit_range(0x1866000, 0xb000), "Memory for the variables of the game");
    const u64 old_base = std::exchange(g_image_base, 0);
    constexpr u64 kFlags = 0x1870000, kCamera = 0x1870100, kOther = 0x1870400;
    constexpr u64 kScripted = u64{1} << 24, kScene = u64{1} << 37, kMenu = u64{1} << 58;
    constexpr float kDegree = 3.14159265f / 180.0f, kAngle = 50.0f * kDegree;
    mem_write<u64>(0x18668e0, kFlags);
    mem_write<u64>(0x18668f0, kCamera);
    const auto picture = [](u64 flags, float place, float angle = kAngle) {  // Degrees shown
        mem_write<u64>(kFlags, flags);
        for (const u64 camera : {kCamera, kOther}) {
            mem_write<float>(camera + 0x170, place);
            mem_write<float>(camera + 0x180, place);
            mem_write<float>(camera + 0x188, 5.0f);
        }
        return camera_angle(kCamera, angle) / kDegree;
    };
    const auto near = [](float a, float b) { return std::fabs(a - b) < 0.01f; };

    picture(0, 0);
    expect(camera_angle(kCamera, kAngle) == kAngle && seen_angle(kAngle) == kAngle, "Original: the same angle, bit by bit");
    g_game_options.field_of_view = 65.0f;
    expect(near(picture(0, 100), 65), "Playing after a cut");
    expect(near(seen_angle(kAngle) / kDegree, 65) && near(camera_angle(kOther, kAngle) / kDegree, 65), "Everything agrees with the main camera");
    const float zoomed = picture(0, 200, 30 * kDegree);
    expect(zoomed > 39 && zoomed < 41, "Other cameras also see 1.37 times more");
    expect(near(picture(kScene, 300), 50) && seen_angle(kAngle) == kAngle, "Scenes keep the original");
    expect(near(picture(0, 400), 65) && near(picture(kScripted, 500), 50), "Shots without control of the character too");
    expect(near(picture(0, 600), 65) && near(picture(kMenu, 700), 50), "And menus");

    float last = 50, largest_step = 0;
    for (int i = 0; i < 30; ++i) {
        const float now = picture(0, 700.0f + 0.1f * static_cast<float>(i));
        largest_step = std::max(largest_step, now - last);
        last = now;
    }
    expect(near(last, 65) && largest_step < 0.6f, "Without a cut it takes half a second");
    expect(picture(kScene, 703) > 64 && near(picture(kScene, 800), 50), "And a cut ends it");

    // The menu over the game changes the option in the middle of a shot, and lets the game make only two pictures
    picture(0, 900);
    for (const float view : {55.0f, 60.0f, 70.0f, 50.0f, 55.0f, 60.0f, 55.0f, 50.0f}) {
        g_game_options.field_of_view = view;
        expect(near(picture(0, 900), view) && near(seen_angle(kAngle) / kDegree, view), "Another choice shows at once");
    }
    expect(camera_angle(kCamera, kAngle) == kAngle && seen_angle(kAngle) == kAngle, "Original again, bit by bit");
    g_game_options = {};
    g_image_base = old_base;
    mem_release_arena();
}

// An effect that moves with the camera has the same place and size in the picture with any field of view and shape
void test_effects_in_picture() {
    expect(mem_reserve_arena(0x2000000) && mem_commit_range(0x1866000, 0xb000), "Memory for the variables of the game");
    const u64 old_base = std::exchange(g_image_base, 0);
    constexpr u64 kFlags = 0x1870000, kCamera = 0x1870100, kEffect = 0x1870400, kClass = 0x1870900, kObject = 0x1870a00, kOther = 0x1870b00;
    constexpr u64 kEntry = 0x1870c00, kEffects = 0x186e000;
    constexpr float kAngle = 50.0f * 3.14159265f / 180.0f;
    mem_write<u64>(0x18668e0, kFlags);
    mem_write<u64>(0x18668f0, kCamera);
    mem_write<float>(kCamera + 0x94, kAngle);
    mem_write<u64>(kEffects + 0x1ec8, kEntry);
    mem_write<u64>(kEntry + 0x30, kObject);
    mem_write<u64>(kEffect, kClass);
    mem_write<u64>(kEffect + 0x38, kEffects);
    // The camera is at 10, 20, 30 and looks towards -x: its right is -z
    const float matrix[12] = {0, 0, 1, 10, 0, 1, 0, 20, -1, 0, 0, 30};
    for (u64 i = 0; i < 12; ++i) {
        mem_write<float>(kObject + 0x10 + 4 * i, matrix[i]);
        mem_write<float>(kOther + 0x10 + 4 * i, matrix[i]);
    }

    struct Seen {
        float right, up, away, width, height, depth, radius;
    };
    const auto keep = [](const Seen& e, u64 object = kObject, u64 update = 0xe6358c) {
        mem_write<u64>(kEffect + 0x60, object);
        mem_write<u64>(kClass + 0x18, update);
        const float values[7] = {10 - e.away, 20 + e.up, 30 - e.right, e.width, e.height, e.depth, e.radius};
        const u64 at[7] = {0x1c0, 0x1c4, 0x1c8, 0x220, 0x224, 0x228, 0x14c};
        float now[7];
        for (int i = 0; i < 7; ++i) mem_write<float>(kEffect + at[i], values[i]);
        keep_in_picture(kEffect);
        bool same = true;
        for (int i = 0; i < 7; ++i) same &= (now[i] = mem_read<float>(kEffect + at[i])) == values[i];
        return std::pair{Seen{30 - now[2], now[1] - 20, 10 - now[0], now[3], now[4], now[5], now[6]}, same};
    };
    const auto is = [](const Seen& a, const Seen& b) {
        const auto near = [](float x, float y) { return std::fabs(x - y) < 1e-4f; };
        return near(a.right, b.right) && near(a.up, b.up) && near(a.away, b.away) && near(a.width, b.width) && near(a.height, b.height) &&
               near(a.depth, b.depth) && near(a.radius, b.radius);
    };
    const Seen sheet{0, 0, 0.2f, 0.3328f, 0.1872f, 1, 0.2f};  // The colour of the water: the whole picture
    const Seen drop{0.1f, -0.05f, 0.5f, 0.06f, 0.04f, 0.02f, 0.05f};

    camera_angle(kCamera, kAngle);
    expect(keep(sheet).second && keep(drop).second, "Original: nothing changes, bit by bit");

    g_game_options.wider = 1.3125f;
    expect(is(keep(sheet).first, {0, 0, 0.2f, 0.3328f * 1.3125f, 0.1872f, 1, 0.2f * 1.3125f}), "The whole of a wider picture");
    expect(is(keep(drop).first, drop), "In a wider picture a drop keeps its shape");

    g_game_options.field_of_view = 65.0f;
    mem_write<float>(kCamera + 0x170, 100.0f);  // A cut
    camera_angle(kCamera, kAngle);
    const float k = std::tan(65.0f / 50.0f * kAngle / 2) / std::tan(kAngle / 2);
    expect(is(keep(sheet).first, {0, 0, 0.2f, 0.3328f * k * 1.3125f, 0.1872f * k, k, 0.2f * k * 1.3125f}), "With a larger field of view too");
    g_game_options.wider = 1.0f;
    expect(is(keep(sheet).first, {0, 0, 0.2f, 0.3328f * k, 0.1872f * k, k, 0.2f * k}), "And in the original shape");
    expect(is(keep(drop).first, {0.1f * k, -0.05f * k, 0.5f, 0.06f * k, 0.04f * k, 0.02f * k, 0.05f * k}), "A drop goes to its place at the same distance");
    expect(keep(sheet, kOther).second && keep(sheet, 0).second, "Effects of other objects, or of none, are part of the world");
    expect(keep(sheet, kObject, 0xe97f0c).second, "What makes other effects does not change twice");
    mem_write<u64>(kEffects + 0x1ec8, 0);
    expect(keep(sheet).second, "Before there is a camera");

    g_game_options = {};
    camera_angle(kCamera, kAngle);
    g_image_base = old_base;
    mem_release_arena();
}

void test_lifter_smoke() {
    b2::NsoModule nso{};
    nso.header.text = {0, 0, 16};
    nso.image.assign(0x100, 0);
    // Function: ADD x0, x0, x1; RET
    const b2::u32 insns[2] = {0x8B010000u, 0xD65F03C0u};
    std::memcpy(nso.image.data(), insns, sizeof(insns));

    b2::analysis::ProgramAnalysis prog{};
    b2::analysis::Function fn{};
    fn.start = 0;
    fn.end = 8;
    prog.functions.push_back(fn);

    std::ostringstream oss;
    b2::recomp::RecompOptions opts{};
    b2::recomp::RecompStats stats{};
    b2::recomp::emit_function_cpp(nso, prog, fn, opts, oss, stats);
    expect(stats.insns_lifted == 2 && stats.insns_unsupported == 0, "Lifter emits 2 insns with 0 unsupported");
    expect(oss.str().find("void sub_0(CpuContext& __restrict ctx)") != std::string::npos, "Lifter emits sub_0");
}

// The game multiplies rand() by 2^-31 to get a value in [0, 1], so results must span 31 bits.
void test_hle_rand_range() {
    b2::hle::register_all_libc();
    const auto rand_fn = b2::hle::find_import("rand");
    expect(rand_fn != nullptr, "rand is registered");
    if (!rand_fn) return;
    CpuContext ctx{};
    constexpr int kSamples = 4096;
    int per_quarter[4]{};
    bool in_range = true;
    for (int i = 0; i < kSamples; ++i) {
        rand_fn(ctx);
        in_range = in_range && ctx.x[0] <= 0x7FFFFFFFULL;
        ++per_quarter[(ctx.x[0] >> 29) & 3u];
    }
    expect(in_range, "rand returns 0..2^31-1");
    for (int n : per_quarter) expect(n > kSamples / 8, "rand covers the whole range evenly");
}

// Several threads reach the same function-local static at once: one constructs it, the others must wait for it.
void test_hle_static_guard() {
    alignas(16) static u8 mem[4096]{};
    mem_attach_external(mem, sizeof(mem), 0);
    b2::hle::register_all_libc();
    const auto acquire = b2::hle::find_import("__cxa_guard_acquire");
    const auto release = b2::hle::find_import("__cxa_guard_release");
    expect(acquire && release, "static guards are registered");
    if (!acquire || !release) return;
    constexpr u64 kGuard = 0x100;
    std::atomic<int> constructions{0};
    std::atomic<int> early_uses{0};
    std::atomic<bool> constructed{false};
    std::vector<std::thread> threads;
    for (int i = 0; i < 8; ++i) {
        threads.emplace_back([&] {
            CpuContext ctx{};
            ctx.x[0] = kGuard;
            acquire(ctx);
            if (ctx.x[0] != 0) {
                ++constructions;
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                constructed = true;
                ctx.x[0] = kGuard;
                release(ctx);
            } else if (!constructed) {
                ++early_uses;
            }
        });
    }
    for (auto& t : threads) t.join();
    expect(constructions == 1, "a static is constructed exactly once");
    expect(early_uses == 0, "no thread uses a static before it is constructed");
}

struct TestHeapPolicy {
    static constexpr u32 kNumBuckets = 64u;
    static constexpr u64 kPrefix = 0x40ULL;
    static constexpr u32 kKeyShift = 4u;
    static u32 bucket_of(u64 len) { return static_cast<u32>(std::bit_width(len)) - 1u; }
};

// Random allocations and frees, checked against a plain map of the live blocks.
void test_range_heap() {
    constexpr u64 kStart = 0x10000ULL;
    constexpr u64 kSize = 0x40000ULL;
    b2::hle::RangeHeap<TestHeapPolicy> heap;
    expect(heap.add_range(kStart, kSize), "range is added");
    expect(!heap.add_range(kStart + kSize / 2, 64), "overlapping range is rejected");

    std::map<u64, u64> live;  // user address -> size
    std::mt19937 rng(1234);
    bool aligned = true, inside = true, disjoint = true, sizes_ok = true, frees_ok = true;
    u32 failed = 0;
    for (int i = 0; i < 200000; ++i) {
        // Alternate between phases that fill the heap and phases that drain it
        const bool filling = ((i / 5000) % 2) == 0;
        if (live.empty() || rng() % 100u < (filling ? 70u : 30u)) {
            const u64 size = 16u * (1u + rng() % 64u);
            const u64 align = 16ULL << (rng() % 5u);
            u64 addr = 0;
            if (!heap.alloc(size, align, addr)) {
                ++failed;
                continue;
            }
            aligned = aligned && addr % align == 0;
            inside = inside && addr >= kStart + TestHeapPolicy::kPrefix && addr + size <= kStart + kSize;
            const auto next = live.lower_bound(addr);
            if (next != live.end()) disjoint = disjoint && addr + size <= next->first - TestHeapPolicy::kPrefix;
            if (next != live.begin()) {
                const auto prev = std::prev(next);
                disjoint = disjoint && prev->first + prev->second <= addr - TestHeapPolicy::kPrefix;
            }
            live.emplace(addr, size);
        } else {
            auto it = live.lower_bound(kStart + rng() % kSize);
            if (it == live.end()) it = live.begin();
            sizes_ok = sizes_ok && heap.size_of(it->first) == it->second;
            frees_ok = frees_ok && heap.free(it->first) && !heap.free(it->first);
            live.erase(it);
        }
    }
    expect(aligned && inside && disjoint, "blocks are aligned, inside the range and never overlap");
    expect(sizes_ok && frees_ok, "sizes are kept and a block can be freed only once");
    expect(failed > 0, "the test also covers a full heap");
    for (const auto& [addr, size] : live) heap.free(addr);
    expect(heap.total_free() == kSize && heap.largest_free() == kSize - TestHeapPolicy::kPrefix,
           "freed blocks merge back into one");
}

}  // namespace

int main() {
    test_flags_and_carry();
    test_bitfields_div_mul();
    test_fp_and_neon();
    test_exclusives_llsc();
    test_list_of_free_objects();
    test_store_release_load_acquire_order();
    test_reciprocal_estimates();
    test_reciprocal_estimate_lifting();
    test_lifter_smoke();
    test_game_patches();
    test_mouse_turns_camera();
    test_button_signs();
    test_distances();
    test_field_of_view();
    test_effects_in_picture();
    test_wider_picture();
    test_scenes_at_60();
    test_hle_rand_range();
    test_hle_static_guard();
    test_range_heap();

    if (g_failures == 0) {
        std::cout << "[PASS] All b2_isa_tests passed.\n";
        return 0;
    }
    std::cerr << "[FAIL] " << g_failures << " ISA test(s) failed.\n";
    return 1;
}
