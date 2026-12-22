#pragma once

#include "common/types.hpp"

#include <cstdint>
#include <string>

namespace b2::a64 {

enum class InsnGroup : u8 {
    DataProcImm,
    BranchSystem,
    LoadStore,
    DataProcReg,
    ScalarFp,
    SimdNeon,
    Crypto,
    LseAtomic,
    Unknown,
};

// ARMv8 condition codes (bits[3:0])
enum class Cond : u8 {
    EQ = 0x0, NE = 0x1, CS = 0x2, CC = 0x3,
    MI = 0x4, PL = 0x5, VS = 0x6, VC = 0x7,
    HI = 0x8, LS = 0x9, GE = 0xA, LT = 0xB,
    GT = 0xC, LE = 0xD, AL = 0xE, NV = 0xF,
};

enum class ShiftType : u8 {
    LSL = 0,
    LSR = 1,
    ASR = 2,
    ROR = 3,
};

enum class ExtendType : u8 {
    None = 0xFF,
    UXTB = 0, UXTH = 1, UXTW = 2, UXTX = 3,
    SXTB = 4, SXTH = 5, SXTW = 6, SXTX = 7,
};

enum class AddrMode : u8 {
    None = 0,
    Offset,      // [Xn, #imm]
    PreIndex,    // [Xn, #imm]!
    PostIndex,   // [Xn], #imm
    RegOffset,   // [Xn, Xm/Wm{, ext #amt}]
    Literal,     // PC + imm
};

// Complete ARMv8.0-A opcode enum covering all instructions used by Bayonetta 2.
enum class Opcode : u16 {
    Invalid = 0,

    // --- Data Processing: Immediate ---
    ADR, ADRP,
    ADD_IMM, ADDS_IMM, SUB_IMM, SUBS_IMM,
    AND_IMM, ORR_IMM, EOR_IMM, ANDS_IMM,
    MOVN, MOVZ, MOVK,
    SBFM, BFM, UBFM,
    EXTR,

    // --- Branches, Exception, System ---
    B, BL, B_COND,
    CBZ, CBNZ, TBZ, TBNZ,
    BR, BLR, RET, ERET, DRPS,
    SVC, HVC, SMC, BRK, HLT, UDF,
    NOP, YIELD, WFE, WFI, SEV, SEVL, HINT,
    CLREX, DSB, DMB, ISB,
    MRS, MSR_REG, MSR_IMM, SYS, SYSL,

    // --- Loads and Stores (GPR & Scalar SIMD/FP) ---
    LDR_LIT, LDRSW_LIT, LDR_SIMD_LIT, PRFM_LIT,
    LDRB, LDRH, LDR, LDRSB, LDRSH, LDRSW,
    STRB, STRH, STR, PRFM,
    LDR_SIMD, STR_SIMD,
    LDP, STP, LDPSW, LDNP, STNP,
    LDP_SIMD, STP_SIMD, LDNP_SIMD, STNP_SIMD,
    // Exclusives & Ordered (ARMv8.0-A LL/SC)
    LDXR, LDAXR, STXR, STLXR,
    LDXP, LDAXP, STXP, STLXP,
    LDAR, STLR, LDLAR, STLLR,
    // LSE (ARMv8.1 - kept for completeness)
    LSE_CAS, LSE_ATOMIC,

    // --- Data Processing: Register ---
    UDIV, SDIV, LSLV, LSRV, ASRV, RORV, CRC32,
    RBIT, REV16, REV32, REV, CLZ, CLS,
    AND_REG, BIC_REG, ORR_REG, ORN_REG, EOR_REG, EON_REG, ANDS_REG, BICS_REG,
    ADD_SHIFT, ADDS_SHIFT, SUB_SHIFT, SUBS_SHIFT,
    ADD_EXT, ADDS_EXT, SUB_EXT, SUBS_EXT,
    ADC, ADCS, SBC, SBCS,
    CCMN_REG, CCMP_REG, CCMN_IMM, CCMP_IMM,
    CSEL, CSINC, CSINV, CSNEG,
    MADD, MSUB, SMADDL, SMSUBL, SMULH, UMADDL, UMSUBL, UMULH,

    // --- Scalar Floating-Point ---
    FMOV_REG, FABS, FNEG, FSQRT, FCVT,
    FRINTN, FRINTP, FRINTM, FRINTZ, FRINTA, FRINTX, FRINTI,
    FCMP, FCMPE, FCCMP, FCCMPE,
    FMOV_IMM, FCSEL,
    FMUL, FDIV, FADD, FSUB, FMAX, FMIN, FMAXNM, FMINNM, FNMUL,
    FMADD, FMSUB, FNMADD, FNMSUB,
    SCVTF_INT, UCVTF_INT, SCVTF_FIXED, UCVTF_FIXED,
    FCVTNS, FCVTPS, FCVTMS, FCVTZS, FCVTAS,
    FCVTNU, FCVTPU, FCVTMU, FCVTZU, FCVTAU,
    FCVTZS_FIXED, FCVTZU_FIXED,
    FMOV_FP_TO_GPR, FMOV_GPR_TO_FP,

    // --- Advanced SIMD (NEON) Load/Store Structures ---
    SIMD_LD1_MULT, SIMD_LD2_MULT, SIMD_LD3_MULT, SIMD_LD4_MULT,
    SIMD_ST1_MULT, SIMD_ST2_MULT, SIMD_ST3_MULT, SIMD_ST4_MULT,
    SIMD_LD1_SINGLE, SIMD_LD2_SINGLE, SIMD_LD3_SINGLE, SIMD_LD4_SINGLE,
    SIMD_ST1_SINGLE, SIMD_ST2_SINGLE, SIMD_ST3_SINGLE, SIMD_ST4_SINGLE,
    SIMD_LD1R, SIMD_LD2R, SIMD_LD3R, SIMD_LD4R,

    // --- Advanced SIMD (NEON) Data Processing ---
    SIMD_TBL, SIMD_TBX, SIMD_EXT,
    SIMD_UZP1, SIMD_TRN1, SIMD_ZIP1, SIMD_UZP2, SIMD_TRN2, SIMD_ZIP2,
    SIMD_DUP_ELEM, SIMD_DUP_GPR, SIMD_SMOV, SIMD_UMOV, SIMD_INS_GPR, SIMD_INS_ELEM,
    SIMD_MOVI, SIMD_MVNI, SIMD_ORR_IMM, SIMD_BIC_IMM, SIMD_FMOV_IMM,
    // NEON Shift by immediate
    SIMD_SSHR, SIMD_USHR, SIMD_SSRA, SIMD_USRA, SIMD_SRSHR, SIMD_URSHR, SIMD_SRSRA, SIMD_URSRA,
    SIMD_SRI, SIMD_SHL, SIMD_SLI, SIMD_SQSHL_IMM, SIMD_UQSHL_IMM, SIMD_SQSHLU_IMM,
    SIMD_SHRN, SIMD_RSHRN, SIMD_SQSHRN, SIMD_UQSHRN, SIMD_SQRSHRN, SIMD_UQRSHRN,
    SIMD_SQSHRUN, SIMD_SQRSHRUN, SIMD_SSHLL, SIMD_USHLL,
    SIMD_SCVTF_FIXED, SIMD_UCVTF_FIXED, SIMD_FCVTZS_FIXED, SIMD_FCVTZU_FIXED,
    // NEON Three Same
    SIMD_SHADD, SIMD_UHADD, SIMD_SQADD, SIMD_UQADD, SIMD_SRHADD, SIMD_URHADD,
    SIMD_AND, SIMD_BIC, SIMD_ORR, SIMD_ORN, SIMD_EOR, SIMD_BSL, SIMD_BIT, SIMD_BIF,
    SIMD_SHSUB, SIMD_UHSUB, SIMD_SQSUB, SIMD_UQSUB,
    SIMD_CMGT, SIMD_CMGE, SIMD_CMHI, SIMD_CMHS, SIMD_CMEQ, SIMD_CMTST,
    SIMD_SSHL, SIMD_USHL, SIMD_SQSHL, SIMD_UQSHL, SIMD_SRSHL, SIMD_URSHL, SIMD_SQRSHL, SIMD_UQRSHL,
    SIMD_SMAX, SIMD_UMAX, SIMD_SMIN, SIMD_UMIN, SIMD_SABD, SIMD_UABD, SIMD_SABA, SIMD_UABA,
    SIMD_ADD, SIMD_SUB, SIMD_MLA, SIMD_MLS, SIMD_MUL, SIMD_PMUL,
    SIMD_SMAXP, SIMD_UMAXP, SIMD_SMINP, SIMD_UMINP, SIMD_SQDMULH, SIMD_SQRDMULH, SIMD_ADDP,
    SIMD_FMAXNM, SIMD_FMINNM, SIMD_FMAXNMP, SIMD_FMINNMP,
    SIMD_FMLA, SIMD_FMLS, SIMD_FADD, SIMD_FSUB, SIMD_FADDP, SIMD_FABD,
    SIMD_FMUL, SIMD_FMULX, SIMD_FCMEQ, SIMD_FCMGE, SIMD_FCMGT, SIMD_FACGE, SIMD_FACGT,
    SIMD_FMAX, SIMD_FMIN, SIMD_FMAXP, SIMD_FMINP, SIMD_FRECPS, SIMD_FRSQRTS, SIMD_FDIV,
    // NEON Three Different
    SIMD_SADDL, SIMD_UADDL, SIMD_SADDW, SIMD_UADDW, SIMD_SSUBL, SIMD_USUBL, SIMD_SSUBW, SIMD_USUBW,
    SIMD_ADDHN, SIMD_RADDHN, SIMD_SUBHN, SIMD_RSUBHN,
    SIMD_SABDL, SIMD_UABDL, SIMD_SABAL, SIMD_UABAL,
    SIMD_SMULL, SIMD_UMULL, SIMD_SMLAL, SIMD_UMLAL, SIMD_SMLSL, SIMD_UMLSL,
    SIMD_SQDMULL, SIMD_SQDMLAL, SIMD_SQDMLSL, SIMD_PMULL,
    // NEON Two-reg Misc
    SIMD_REV64, SIMD_REV32, SIMD_REV16, SIMD_SADDLP, SIMD_UADDLP, SIMD_SADALP, SIMD_UADALP,
    SIMD_SUQADD, SIMD_USQADD, SIMD_CLS, SIMD_CLZ, SIMD_CNT, SIMD_NOT, SIMD_RBIT,
    SIMD_SQABS, SIMD_SQNEG, SIMD_ABS, SIMD_NEG,
    SIMD_CMGT0, SIMD_CMGE0, SIMD_CMEQ0, SIMD_CMLE0, SIMD_CMLT0,
    SIMD_FCMGT0, SIMD_FCMGE0, SIMD_FCMEQ0, SIMD_FCMLE0, SIMD_FCMLT0,
    SIMD_FABS, SIMD_FNEG, SIMD_FSQRT,
    SIMD_XTN, SIMD_SQXTN, SIMD_UQXTN, SIMD_SQXTUN, SIMD_SHLL,
    SIMD_FCVTN, SIMD_FCVTXN, SIMD_FCVTL,
    SIMD_FRINTN, SIMD_FRINTM, SIMD_FRINTP, SIMD_FRINTZ, SIMD_FRINTA, SIMD_FRINTX, SIMD_FRINTI,
    SIMD_FCVTNS, SIMD_FCVTNU, SIMD_FCVTMS, SIMD_FCVTMU, SIMD_FCVTPS, SIMD_FCVTPU,
    SIMD_FCVTZS, SIMD_FCVTZU, SIMD_FCVTAS, SIMD_FCVTAU,
    SIMD_SCVTF, SIMD_UCVTF, SIMD_URECPE, SIMD_URSQRTE, SIMD_FRECPE, SIMD_FRSQRTE,
    // NEON Across Lanes
    SIMD_SADDLV, SIMD_UADDLV, SIMD_SMAXV, SIMD_UMAXV, SIMD_SMINV, SIMD_UMINV, SIMD_ADDV,
    SIMD_FMAXNMV, SIMD_FMINNMV, SIMD_FMAXV, SIMD_FMINV,
    // NEON Vector x Indexed Element
    SIMD_MUL_ELEM, SIMD_MLA_ELEM, SIMD_MLS_ELEM,
    SIMD_FMUL_ELEM, SIMD_FMULX_ELEM, SIMD_FMLA_ELEM, SIMD_FMLS_ELEM,
    SIMD_SMULL_ELEM, SIMD_UMULL_ELEM, SIMD_SMLAL_ELEM, SIMD_UMLAL_ELEM,
    SIMD_SMLSL_ELEM, SIMD_UMLSL_ELEM,
    SIMD_SQDMULH_ELEM, SIMD_SQRDMULH_ELEM, SIMD_SQDMULL_ELEM, SIMD_SQDMLAL_ELEM, SIMD_SQDMLSL_ELEM,
    // NEON Scalar (exact variants used in main + generic subfamilies)
    SIMD_SCALAR_DUP, SIMD_SCALAR_SCVTF, SIMD_SCALAR_UCVTF, SIMD_SCALAR_FADDP, SIMD_SCALAR_FMUL_ELEM,
    SIMD_SCALAR_PAIRWISE, SIMD_SCALAR_TWOREG_MISC,
    SIMD_SCALAR_THREE_SAME, SIMD_SCALAR_THREE_DIFF, SIMD_SCALAR_SHIFT_IMM, SIMD_SCALAR_ELEM,

    // --- Crypto (used only in sdk, kept for completeness) ---
    CRYPTO_AES, CRYPTO_SHA_3REG, CRYPTO_SHA_2REG,
};

struct DecodedInsn {
    u32 raw = 0;
    u64 pc = 0;
    InsnGroup group = InsnGroup::Unknown;
    Opcode op = Opcode::Invalid;
    const char* mnemonic = "UNKNOWN";

    // Register operands (0..31; 31 = SP or XZR/WZR per instruction semantics)
    u8 rd = 31;   // Destination (or Rt for loads/stores)
    u8 rn = 31;   // First source / base address register
    u8 rm = 31;   // Second source / index register
    u8 ra = 31;   // Third source (MADD/FMADD) / Rt2 (LDP/STP) / Rs (STXR status reg!)

    // Width / element / SIMD qualifiers
    bool sf = false;          // true = 64-bit GPR (X), false = 32-bit GPR (W)
    bool set_flags = false;   // Updates NZCV
    bool is_vec = false;      // SIMD/FP register operand
    bool q = false;           // NEON Q bit (1 = 128-bit, 0 = 64-bit)
    bool is_unsigned = false; // U bit (for SIMD / shifts)
    bool is_second_part = false; // Q bit for narrowing/widening part2 (e.g. XTN2, SMULL2)
    u8 access_bytes = 0;      // Memory access byte size per reg (1, 2, 4, 8, 16)
    u8 elem_size = 0;         // SIMD/FP element size log2: 0=8b, 1=16b, 2=32b, 3=64b
    u8 reg_count = 1;         // Number of vector regs in LD1/ST1..LD4/ST4

    // Modifiers & condition codes
    Cond cond = Cond::AL;
    ShiftType shift_type = ShiftType::LSL;
    ExtendType extend_type = ExtendType::None;
    AddrMode addr_mode = AddrMode::None;
    u8 shift_amt = 0;
    u8 immr = 0;
    u8 imms = 0;
    u8 bit_pos = 0;       // TBZ / TBNZ bit position (0..63)
    u8 nzcv = 0;          // CCMP / CCMN / FCCMP default flags
    u8 elem_index = 0;    // Indexed element / INS / DUP / UMOV / SMOV / EXT index
    u8 elem_index2 = 0;   // INS (elem) source index
    u8 fbits = 0;         // Fixed-point fractional bits (SCVTF/FCVTZS fixed)
    u8 hw = 0;            // MOVZ/MOVN/MOVK shift (0, 16, 32, 48)
    u8 simd_cmode = 0;    // MOVI/MVNI cmode

    // Decoded immediates
    i64 imm = 0;          // Signed immediate / address offset / branch offset
    u64 uimm = 0;         // Unsigned immediate / decoded logical bitmask / expanded FP or SIMD imm

    // Control-flow & special metadata
    bool is_call_direct = false;
    bool is_call_indirect = false;
    bool is_branch_direct = false;
    bool is_branch_indirect = false;
    bool is_ret = false;
    bool is_svc = false;
    bool is_mrs = false;
    bool is_msr = false;
    bool is_exclusive = false;
    bool is_fp16 = false;
    bool has_valid_bitmask = true;
    u64 branch_target = 0;
    u32 sysreg_enc = 0;
    u16 svc_imm = 0;
};

// ARMv8.0-A architectural immediate decoders
bool decode_bitmask(u32 N, u32 imms, u32 immr, bool immediate, u32 reg_size, u64& wmask, u64& tmask);
u32 vfp_expand_imm32(u8 imm8);
u64 vfp_expand_imm64(u8 imm8);
u64 adv_simd_expand_imm(u32 op, u32 cmode, u8 abcdefgh);

const char* group_name(InsnGroup g);
const char* cond_name(Cond c);
const char* shift_name(ShiftType s);
const char* extend_name(ExtendType e);
std::string sysreg_name(u32 sysreg_enc);
std::string format_insn(const DecodedInsn& d);

}  // namespace b2::a64
