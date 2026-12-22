#include "aarch64/decode.hpp"
#include "analysis/program.hpp"
#include "common/lz4.hpp"
#include "loader/nso.hpp"

#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void expect(bool cond, const char* msg) {
    if (!cond) {
        std::cerr << "[FAIL] " << msg << "\n";
        ++g_failures;
    }
}

void test_lz4_literals_and_rle() {
    // 1 literal 'A', then match offset=1, len=4+1=5 -> "AAAAAA" (6 bytes total)
    const std::vector<b2::u8> src = {
        0x11,       // lit_len=1, match_len_minus_4=1 (match_len=5)
        'A',        // literal
        0x01, 0x00  // offset=1
    };
    std::vector<b2::u8> dst;
    std::string err;
    expect(b2::lz4_decompress_block(src, dst, 6, err), "LZ4 RLE block should decompress");
    expect(dst.size() == 6 && std::string(dst.begin(), dst.end()) == "AAAAAA", "LZ4 RLE output should be AAAAAA");
}

void test_aarch64_core_decode() {
    // NOP: 0xD503201F
    auto d = b2::a64::decode_insn(0xD503201Fu, 0x1000);
    expect(d.group == b2::a64::InsnGroup::BranchSystem && std::string(d.mnemonic) == "NOP", "Decode NOP");

    // RET: 0xD65F03C0
    d = b2::a64::decode_insn(0xD65F03C0u, 0x1004);
    expect(d.is_ret && std::string(d.mnemonic) == "RET", "Decode RET");

    // BL +0x10: 0x94000004
    d = b2::a64::decode_insn(0x94000004u, 0x1000);
    expect(d.is_call_direct && d.branch_target == 0x1010, "Decode BL target");

    // BLR X8: 0xD63F0100
    d = b2::a64::decode_insn(0xD63F0100u, 0x1000);
    expect(d.is_call_indirect && std::string(d.mnemonic) == "BLR", "Decode BLR");

    // MRS X0, TPIDR_EL0: 0xD53BD040
    d = b2::a64::decode_insn(0xD53BD040u, 0x1000);
    expect(d.is_mrs && b2::a64::sysreg_name(d.sysreg_enc) == "TPIDR_EL0", "Decode MRS TPIDR_EL0");

    // MRS X0, CNTVCT_EL0: 0xD53BE040
    d = b2::a64::decode_insn(0xD53BE040u, 0x1000);
    expect(d.is_mrs && b2::a64::sysreg_name(d.sysreg_enc) == "CNTVCT_EL0", "Decode MRS CNTVCT_EL0");

    // ADRP X0, #0x1000: 0x90000000
    d = b2::a64::decode_insn(0x90000000u, 0x1000);
    expect(d.group == b2::a64::InsnGroup::DataProcImm && std::string(d.mnemonic) == "ADRP", "Decode ADRP");

    // STP X29, X30, [SP, #-16]!: 0xA9BF7BFD
    d = b2::a64::decode_insn(0xA9BF7BFDu, 0x1000);
    expect(d.group == b2::a64::InsnGroup::LoadStore && std::string(d.mnemonic) == "STP", "Decode STP");

    // LDAXR W8, [X0]: 0x885FFC08
    d = b2::a64::decode_insn(0x885FFC08u, 0x1000);
    expect(d.is_exclusive && std::string(d.mnemonic) == "LDAXR", "Decode LDAXR");

    // SIMD ST1 single: 0x4D009100
    d = b2::a64::decode_insn(0x4D009100u, 0x1000);
    expect(d.group == b2::a64::InsnGroup::SimdNeon && std::string(d.mnemonic) == "SIMD.ST1 (single)", "Decode SIMD ST1 single");

    // SIMD LD1 multiple: 0x4C400998
    d = b2::a64::decode_insn(0x4C400998u, 0x1000);
    expect(d.group == b2::a64::InsnGroup::SimdNeon, "Decode SIMD LDn multiple");

    // Clang trap UDF: 0xE7FFDEFE
    d = b2::a64::decode_insn(0xE7FFDEFEu, 0x1000);
    expect(d.op == b2::a64::Opcode::UDF && std::string(d.mnemonic) == "UDF", "Decode Clang UDF trap");

    // ADRP X16, 0x1760000 from PC 0x1200000: imm = +0x560000 -> pages = 0x560
    // Verify ADR/ADRP page math & operand fields
    d = b2::a64::decode_insn(0x90000010u, 0x1200123);  // ADRP x16, #0
    expect(d.op == b2::a64::Opcode::ADRP && d.rd == 16 && d.uimm == 0x1200000, "Decode ADRP page alignment");

    // STP X29, X30, [SP, #-16]! -> rd=29, ra=30, rn=31, imm=-16, PreIndex
    d = b2::a64::decode_insn(0xA9BF7BFDu, 0x1000);
    expect(d.op == b2::a64::Opcode::STP && d.rd == 29 && d.ra == 30 && d.rn == 31 &&
           d.imm == -16 && d.addr_mode == b2::a64::AddrMode::PreIndex && d.sf && d.access_bytes == 8,
           "Decode STP pre-index operands");

    // DecodeBitMasks tests:
    b2::u64 wmask = 0, tmask = 0;
    // ORR X0, XZR, #0xFF: N=1, immr=0, imms=7
    expect(b2::a64::decode_bitmask(1, 7, 0, true, 64, wmask, tmask) && wmask == 0xFFULL, "Bitmask 0xFF");
    // AND W0, W0, #0x55555555: N=0, immr=0, imms=0b111100
    expect(b2::a64::decode_bitmask(0, 0x3C, 0, true, 32, wmask, tmask) && wmask == 0x55555555ULL, "Bitmask 0x55555555");
    // ORR X0, XZR, #0xFFFFFFFFFFFFFFFE: N=1, immr=63, imms=62
    expect(b2::a64::decode_bitmask(1, 62, 63, true, 64, wmask, tmask) && wmask == 0xFFFFFFFFFFFFFFFEULL, "Bitmask -2");

    // VFPExpandImm tests: 0x70 -> 1.0f / 1.0, 0x00 -> 2.0f / 2.0, 0xF0 -> -1.0f
    expect(b2::a64::vfp_expand_imm32(0x70) == 0x3F800000u, "VFPExpandImm32 1.0f");
    expect(b2::a64::vfp_expand_imm32(0x00) == 0x40000000u, "VFPExpandImm32 2.0f");
    expect(b2::a64::vfp_expand_imm32(0xF0) == 0xBF800000u, "VFPExpandImm32 -1.0f");
    expect(b2::a64::vfp_expand_imm64(0x70) == 0x3FF0000000000000ULL, "VFPExpandImm64 1.0");

    // AdvSIMDExpandImm tests:
    // cmode=14, op=1 (bytemask): 0xA5 -> 0xFF00FF0000FF00FF
    expect(b2::a64::adv_simd_expand_imm(1, 14, 0xA5) == 0xFF00FF0000FF00FFULL, "AdvSIMDExpandImm 64-bit bytemask");
    // cmode=15, op=0 (f32 1.0f x2): 0x70 -> 0x3F8000003F800000
    expect(b2::a64::adv_simd_expand_imm(0, 15, 0x70) == 0x3F8000003F800000ULL, "AdvSIMDExpandImm f32 1.0f");
}

void test_synthetic_jump_table_and_plt() {
    // Build a synthetic NsoModule with:
    //   .text at 0x0 (size 0x100)
    //   .rodata at 0x1000 (size 0x100) holding a 3-entry signed-32 jump table at 0x1000
    //   .data at 0x2000 (size 0x100) holding a GOT slot at 0x2000
    b2::NsoModule nso{};
    nso.header.text = {0, 0x0, 0x100};
    nso.header.rodata = {0, 0x1000, 0x100};
    nso.header.data = {0, 0x2000, 0x100};
    nso.image.assign(0x3000, 0);

    auto put32 = [&](b2::u64 va, b2::u32 val) {
        std::memcpy(nso.image.data() + va, &val, 4);
    };

    // Function at 0x0..0x40 with 3-case switch jumping to 0x24, 0x28, 0x2c:
    //   0x00: SUBS wzr, w0, #2          (0x7100081F)
    //   0x04: B.HI 0x30                 (0x54000168) -> imm19 = +11 (+0x2c from 0x04 -> 0x30)
    //   0x08: ADRP x9, 0x1000           (0xB0000009) -> imm=+1 page from 0x0 -> 0x1000
    //   0x0C: ADD  x9, x9, #0           (0x91000129)
    //   0x10: LDRSW x8, [x9, x0, UXTX #2] -> size=10, 111000, opc=10, 1, rm=0, opt=011, S=1, 10, rn=9, rt=8
    //         = 0xB8A07928
    //   0x14: ADD  x8, x8, x9           (0x8B090108)
    //   0x18: BR   x8                   (0xD61F0100)
    //   0x24..0x30: RET                 (0xD65F03C0)
    put32(0x00, 0x7100081Fu);
    put32(0x04, 0x54000168u);
    put32(0x08, 0xB0000009u);
    put32(0x0C, 0x91000129u);
    put32(0x10, 0xB8A07928u);
    put32(0x14, 0x8B090108u);
    put32(0x18, 0xD61F0100u);
    put32(0x24, 0xD65F03C0u);
    put32(0x28, 0xD65F03C0u);
    put32(0x2C, 0xD65F03C0u);
    put32(0x30, 0xD65F03C0u);

    // Jump table entries at 0x1000: offsets relative to 0x1000
    put32(0x1000, static_cast<b2::u32>(static_cast<b2::i32>(0x24 - 0x1000)));
    put32(0x1004, static_cast<b2::u32>(static_cast<b2::i32>(0x28 - 0x1000)));
    put32(0x1008, static_cast<b2::u32>(static_cast<b2::i32>(0x2C - 0x1000)));

    // Synthetic PLT stub at 0x80..0x90 targeting GOT at 0x2000:
    //   0x80: ADRP x16, 0x2000          (0xD0000010) -> imm=+2 pages from 0x0 -> 0x2000
    //   0x84: LDR  x17, [x16, #0]       (0xF9400211)
    //   0x88: ADD  x16, x16, #0         (0x91000210)
    //   0x8C: BR   x17                  (0xD61F0220)
    put32(0x80, 0xD0000010u);
    put32(0x84, 0xF9400211u);
    put32(0x88, 0x91000210u);
    put32(0x8C, 0xD61F0220u);

    b2::Mod0Info mod0{};
    b2::ElfSymbol sym{};
    sym.index = 0;
    sym.name = "nvnBootstrapLoader";
    mod0.symbols.push_back(sym);
    mod0.rela_plt.push_back(b2::ElfRela{0x2000, 0, 1026u, 0});

    b2::EhFrameInfo eh{};
    eh.parsed = true;
    eh.functions.push_back(b2::FunctionRange{0x0, 0x40, false, 0});

    const auto prog = b2::analysis::analyze_program(nso, mod0, eh);
    expect(prog.stats.plt_stubs_resolved == 1 && prog.plt_stubs[0].symbol_name == "nvnBootstrapLoader",
           "Synthetic PLT stub resolution");
    expect(prog.stats.br_jump_tables == 1 && prog.stats.br_unresolved == 0,
           "Synthetic Jump Table recovery");
    expect(!prog.functions.empty() && prog.functions[0].jump_tables.size() == 1 &&
           prog.functions[0].jump_tables[0].targets.size() == 3 &&
           prog.functions[0].jump_tables[0].targets[0] == 0x24 &&
           prog.functions[0].jump_tables[0].targets[1] == 0x28 &&
           prog.functions[0].jump_tables[0].targets[2] == 0x2C,
           "Synthetic Jump Table exact targets");
}

}  // namespace

int main() {
    test_lz4_literals_and_rle();
    test_aarch64_core_decode();
    test_synthetic_jump_table_and_plt();

    if (g_failures == 0) {
        std::cout << "[PASS] All b2_tests passed.\n";
        return 0;
    }
    std::cerr << "[FAIL] " << g_failures << " test(s) failed.\n";
    return 1;
}
