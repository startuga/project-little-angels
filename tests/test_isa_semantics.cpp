#include "aarch64/decode.hpp"
#include "recomp/lifter.hpp"
#include "runtime/recomp_helpers.hpp"

#include <cmath>
#include <iostream>
#include <limits>
#include <sstream>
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
    expect(oss.str().find("void sub_0(CpuContext& ctx)") != std::string::npos, "Lifter emits sub_0");
}

}  // namespace

int main() {
    test_flags_and_carry();
    test_bitfields_div_mul();
    test_fp_and_neon();
    test_exclusives_llsc();
    test_lifter_smoke();

    if (g_failures == 0) {
        std::cout << "[PASS] All b2_isa_tests passed.\n";
        return 0;
    }
    std::cerr << "[FAIL] " << g_failures << " ISA test(s) failed.\n";
    return 1;
}
