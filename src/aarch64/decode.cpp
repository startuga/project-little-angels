#include "aarch64/decode.hpp"

#include <bit>
#include <cstdio>

namespace b2::a64 {

namespace {

inline u32 bits(u32 v, unsigned hi, unsigned lo) {
    return (v >> lo) & ((1u << (hi - lo + 1)) - 1u);
}

inline u32 bit(u32 v, unsigned idx) {
    return (v >> idx) & 1u;
}

inline i64 sign_extend(u64 val, unsigned width) {
    const u64 shift = 64u - width;
    return static_cast<i64>(val << shift) >> shift;
}

inline u64 replicate(u64 val, u32 esize, u32 reg_size) {
    u64 res = 0;
    for (u32 pos = 0; pos < reg_size; pos += esize) {
        res |= (val << pos);
    }
    return res;
}

inline u64 ror_bits(u64 val, u32 r, u32 esize) {
    if (r == 0) return val;
    const u64 mask = (esize == 64) ? ~0ULL : ((1ULL << esize) - 1ULL);
    val &= mask;
    return ((val >> r) | (val << (esize - r))) & mask;
}

DecodedInsn decode_dp_imm(u32 raw, u64 pc) {
    DecodedInsn d{};
    d.raw = raw;
    d.pc = pc;
    d.group = InsnGroup::DataProcImm;
    d.sf = bit(raw, 31) != 0;
    d.rd = static_cast<u8>(bits(raw, 4, 0));

    const u32 op0 = bits(raw, 25, 23);
    switch (op0) {
        case 0b000:
        case 0b001: {  // ADR / ADRP
            const bool is_adrp = bit(raw, 31) != 0;
            const u64 raw_imm = (static_cast<u64>(bits(raw, 23, 5)) << 2) | bits(raw, 30, 29);
            d.sf = true;
            if (is_adrp) {
                d.op = Opcode::ADRP;
                d.mnemonic = "ADRP";
                d.imm = sign_extend(raw_imm, 21) << 12;
                d.uimm = static_cast<u64>(static_cast<i64>(pc & ~0xFFFULL) + d.imm);
            } else {
                d.op = Opcode::ADR;
                d.mnemonic = "ADR";
                d.imm = sign_extend(raw_imm, 21);
                d.uimm = static_cast<u64>(static_cast<i64>(pc) + d.imm);
            }
            return d;
        }
        case 0b010: {  // Add/subtract (immediate)
            d.rn = static_cast<u8>(bits(raw, 9, 5));
            d.shift_amt = bit(raw, 22) ? 12 : 0;
            d.uimm = static_cast<u64>(bits(raw, 21, 10)) << d.shift_amt;
            d.imm = static_cast<i64>(d.uimm);
            const bool sub = bit(raw, 30) != 0;
            d.set_flags = bit(raw, 29) != 0;
            if (!sub && !d.set_flags) { d.op = Opcode::ADD_IMM; d.mnemonic = "ADD (imm)"; }
            else if (!sub && d.set_flags) { d.op = Opcode::ADDS_IMM; d.mnemonic = "ADDS (imm)"; }
            else if (sub && !d.set_flags) { d.op = Opcode::SUB_IMM; d.mnemonic = "SUB (imm)"; }
            else { d.op = Opcode::SUBS_IMM; d.mnemonic = "SUBS (imm)"; }
            return d;
        }
        case 0b100: {  // Logical (immediate)
            d.rn = static_cast<u8>(bits(raw, 9, 5));
            const u32 N = bit(raw, 22);
            d.immr = static_cast<u8>(bits(raw, 21, 16));
            d.imms = static_cast<u8>(bits(raw, 15, 10));
            u64 wmask = 0;
            u64 tmask = 0;
            d.has_valid_bitmask = decode_bitmask(N, d.imms, d.immr, true, d.sf ? 64u : 32u, wmask, tmask);
            d.uimm = wmask;
            const u32 opc = bits(raw, 30, 29);
            switch (opc) {
                case 0: d.op = Opcode::AND_IMM; d.mnemonic = "AND (imm)"; break;
                case 1: d.op = Opcode::ORR_IMM; d.mnemonic = "ORR (imm)"; break;
                case 2: d.op = Opcode::EOR_IMM; d.mnemonic = "EOR (imm)"; break;
                case 3: d.op = Opcode::ANDS_IMM; d.mnemonic = "ANDS (imm)"; d.set_flags = true; break;
            }
            return d;
        }
        case 0b101: {  // Move wide (immediate)
            d.hw = static_cast<u8>(bits(raw, 22, 21) * 16);
            d.shift_amt = d.hw;
            d.uimm = bits(raw, 20, 5);
            const u32 opc = bits(raw, 30, 29);
            switch (opc) {
                case 0: d.op = Opcode::MOVN; d.mnemonic = "MOVN"; break;
                case 2: d.op = Opcode::MOVZ; d.mnemonic = "MOVZ"; break;
                case 3: d.op = Opcode::MOVK; d.mnemonic = "MOVK"; break;
                default: d.group = InsnGroup::Unknown; d.op = Opcode::Invalid; d.mnemonic = "UNKNOWN_MOVW"; break;
            }
            return d;
        }
        case 0b110: {  // Bitfield (SBFM, BFM, UBFM)
            d.rn = static_cast<u8>(bits(raw, 9, 5));
            const u32 N = bit(raw, 22);
            d.immr = static_cast<u8>(bits(raw, 21, 16));
            d.imms = static_cast<u8>(bits(raw, 15, 10));
            u64 wmask = 0;
            u64 tmask = 0;
            d.has_valid_bitmask = decode_bitmask(N, d.imms, d.immr, false, d.sf ? 64u : 32u, wmask, tmask);
            d.uimm = wmask;
            d.imm = static_cast<i64>(tmask);
            const u32 opc = bits(raw, 30, 29);
            switch (opc) {
                case 0: d.op = Opcode::SBFM; d.mnemonic = "SBFM"; break;
                case 1: d.op = Opcode::BFM; d.mnemonic = "BFM"; break;
                case 2: d.op = Opcode::UBFM; d.mnemonic = "UBFM"; break;
                default: d.group = InsnGroup::Unknown; d.op = Opcode::Invalid; d.mnemonic = "UNKNOWN_BFM"; break;
            }
            return d;
        }
        case 0b111: {  // Extract (EXTR)
            if (bits(raw, 30, 29) == 0 && bit(raw, 21) == 0) {
                d.op = Opcode::EXTR;
                d.mnemonic = "EXTR";
                d.rn = static_cast<u8>(bits(raw, 9, 5));
                d.rm = static_cast<u8>(bits(raw, 20, 16));
                d.imms = static_cast<u8>(bits(raw, 15, 10));
                d.shift_amt = d.imms;
                return d;
            }
            d.group = InsnGroup::Unknown;
            d.mnemonic = "UNKNOWN_EXTR";
            return d;
        }
        default:
            d.group = InsnGroup::Unknown;
            d.mnemonic = "UNKNOWN_DP_IMM";
            return d;
    }
}

DecodedInsn decode_branch_sys(u32 raw, u64 pc) {
    DecodedInsn d{};
    d.raw = raw;
    d.pc = pc;
    d.group = InsnGroup::BranchSystem;

    const u32 op0 = bits(raw, 31, 29);

    // Conditional branch (immediate): 01010100 imm19 0 cond
    if (op0 == 0b010 && bit(raw, 25) == 0 && bit(raw, 24) == 0 && bit(raw, 4) == 0) {
        d.op = Opcode::B_COND;
        d.mnemonic = "B.cond";
        d.cond = static_cast<Cond>(bits(raw, 3, 0));
        d.is_branch_direct = true;
        d.imm = sign_extend(bits(raw, 23, 5), 19) << 2;
        d.branch_target = static_cast<u64>(static_cast<i64>(pc) + d.imm);
        return d;
    }

    // Exception generation: 11010100 opc imm16 op2 LL
    if (op0 == 0b110 && bits(raw, 25, 24) == 0b00) {
        const u32 opc = bits(raw, 23, 21);
        const u32 op2 = bits(raw, 4, 2);
        const u32 ll = bits(raw, 1, 0);
        d.svc_imm = static_cast<u16>(bits(raw, 20, 5));
        d.uimm = d.svc_imm;
        if (op2 == 0) {
            if (opc == 0 && ll == 1) { d.op = Opcode::SVC; d.mnemonic = "SVC"; d.is_svc = true; return d; }
            if (opc == 0 && ll == 2) { d.op = Opcode::HVC; d.mnemonic = "HVC"; return d; }
            if (opc == 0 && ll == 3) { d.op = Opcode::SMC; d.mnemonic = "SMC"; return d; }
            if (opc == 1 && ll == 0) { d.op = Opcode::BRK; d.mnemonic = "BRK"; return d; }
            if (opc == 2 && ll == 0) { d.op = Opcode::HLT; d.mnemonic = "HLT"; return d; }
        }
        d.group = InsnGroup::Unknown;
        d.mnemonic = "UNKNOWN_EXC";
        return d;
    }

    // System instructions: 1101010100 L op0 op1 CRn CRm op2 Rt
    if (op0 == 0b110 && bits(raw, 25, 22) == 0b0100) {
        const u32 L = bit(raw, 21);
        const u32 sys_op0 = bits(raw, 20, 19);
        const u32 sys_op1 = bits(raw, 18, 16);
        const u32 crn = bits(raw, 15, 12);
        const u32 crm = bits(raw, 11, 8);
        const u32 sys_op2 = bits(raw, 7, 5);
        const u32 rt = bits(raw, 4, 0);
        d.rd = static_cast<u8>(rt);
        d.sf = true;

        if (L == 0 && sys_op0 == 0 && crn == 4 && rt == 31) {
            d.op = Opcode::MSR_IMM;
            d.mnemonic = "MSR (imm)";
            d.uimm = crm;
            return d;
        }
        if (L == 0 && sys_op0 == 0 && sys_op1 == 3 && crn == 2 && rt == 31) {
            const u32 hint = (crm << 3) | sys_op2;
            d.uimm = hint;
            switch (hint) {
                case 0: d.op = Opcode::NOP; d.mnemonic = "NOP"; break;
                case 1: d.op = Opcode::YIELD; d.mnemonic = "YIELD"; break;
                case 2: d.op = Opcode::WFE; d.mnemonic = "WFE"; break;
                case 3: d.op = Opcode::WFI; d.mnemonic = "WFI"; break;
                case 4: d.op = Opcode::SEV; d.mnemonic = "SEV"; break;
                case 5: d.op = Opcode::SEVL; d.mnemonic = "SEVL"; break;
                default: d.op = Opcode::HINT; d.mnemonic = "HINT"; break;
            }
            return d;
        }
        if (L == 0 && sys_op0 == 0 && sys_op1 == 3 && crn == 3 && rt == 31) {
            d.uimm = crm;
            switch (sys_op2) {
                case 2: d.op = Opcode::CLREX; d.mnemonic = "CLREX"; break;
                case 4: d.op = Opcode::DSB; d.mnemonic = "DSB"; break;
                case 5: d.op = Opcode::DMB; d.mnemonic = "DMB"; break;
                case 6: d.op = Opcode::ISB; d.mnemonic = "ISB"; break;
                default: d.group = InsnGroup::Unknown; d.mnemonic = "BARRIER_UNK"; break;
            }
            return d;
        }
        if (sys_op0 == 1) {
            d.op = L ? Opcode::SYSL : Opcode::SYS;
            d.mnemonic = L ? "SYSL" : "SYS";
            d.sysreg_enc = (sys_op0 << 14) | (sys_op1 << 11) | (crn << 7) | (crm << 3) | sys_op2;
            return d;
        }
        if (sys_op0 >= 2) {
            d.sysreg_enc = (sys_op0 << 14) | (sys_op1 << 11) | (crn << 7) | (crm << 3) | sys_op2;
            if (L) {
                d.op = Opcode::MRS;
                d.mnemonic = "MRS";
                d.is_mrs = true;
            } else {
                d.op = Opcode::MSR_REG;
                d.mnemonic = "MSR (reg)";
                d.is_msr = true;
            }
            return d;
        }
    }

    // Unconditional branch (register): 1101011 opc op2 op3 Rn op4
    if (op0 == 0b110 && bit(raw, 25) == 1) {
        const u32 opc = bits(raw, 24, 21);
        const u32 op2 = bits(raw, 20, 16);
        const u32 op3 = bits(raw, 15, 10);
        const u32 op4 = bits(raw, 4, 0);
        d.rn = static_cast<u8>(bits(raw, 9, 5));
        d.sf = true;
        if (op2 == 0b11111 && op3 == 0 && op4 == 0) {
            switch (opc) {
                case 0: d.op = Opcode::BR; d.mnemonic = "BR"; d.is_branch_indirect = true; return d;
                case 1: d.op = Opcode::BLR; d.mnemonic = "BLR"; d.is_call_indirect = true; return d;
                case 2: d.op = Opcode::RET; d.mnemonic = "RET"; d.is_ret = true; return d;
                case 4: d.op = Opcode::ERET; d.mnemonic = "ERET"; return d;
                case 5: d.op = Opcode::DRPS; d.mnemonic = "DRPS"; return d;
                default: break;
            }
        }
        d.group = InsnGroup::Unknown;
        d.mnemonic = "UNKNOWN_BR_REG";
        return d;
    }

    // Unconditional branch (immediate): op 00101 imm26
    if ((op0 & 0b011) == 0b000) {
        const bool link = bit(raw, 31) != 0;
        d.op = link ? Opcode::BL : Opcode::B;
        d.mnemonic = link ? "BL" : "B";
        d.is_branch_direct = !link;
        d.is_call_direct = link;
        d.imm = sign_extend(bits(raw, 25, 0), 26) << 2;
        d.branch_target = static_cast<u64>(static_cast<i64>(pc) + d.imm);
        return d;
    }

    // Compare and branch (immediate): sf 011010 op imm19 Rt
    if ((op0 & 0b011) == 0b001 && bit(raw, 25) == 0) {
        d.sf = bit(raw, 31) != 0;
        d.rd = static_cast<u8>(bits(raw, 4, 0));
        const bool nz = bit(raw, 24) != 0;
        d.op = nz ? Opcode::CBNZ : Opcode::CBZ;
        d.mnemonic = nz ? "CBNZ" : "CBZ";
        d.is_branch_direct = true;
        d.imm = sign_extend(bits(raw, 23, 5), 19) << 2;
        d.branch_target = static_cast<u64>(static_cast<i64>(pc) + d.imm);
        return d;
    }

    // Test and branch (immediate): b5 011011 op b40 imm14 Rt
    if ((op0 & 0b011) == 0b001 && bit(raw, 25) == 1) {
        d.bit_pos = static_cast<u8>((bit(raw, 31) << 5) | bits(raw, 23, 19));
        d.sf = bit(raw, 31) != 0;
        d.rd = static_cast<u8>(bits(raw, 4, 0));
        const bool nz = bit(raw, 24) != 0;
        d.op = nz ? Opcode::TBNZ : Opcode::TBZ;
        d.mnemonic = nz ? "TBNZ" : "TBZ";
        d.is_branch_direct = true;
        d.imm = sign_extend(bits(raw, 18, 5), 14) << 2;
        d.branch_target = static_cast<u64>(static_cast<i64>(pc) + d.imm);
        return d;
    }

    d.group = InsnGroup::Unknown;
    d.mnemonic = "UNKNOWN_BRANCH";
    return d;
}

DecodedInsn decode_load_store(u32 raw, u64 pc) {
    DecodedInsn d{};
    d.raw = raw;
    d.pc = pc;
    d.group = InsnGroup::LoadStore;

    const u32 op1 = bit(raw, 26);
    const u32 op4 = bits(raw, 11, 10);

    // 1. Advanced SIMD load/store multiple & single structures:
    //    bit[31] == 0, bits[29:25] == 00110
    if (bit(raw, 31) == 0 && bits(raw, 29, 25) == 0b00110) {
        d.group = InsnGroup::SimdNeon;
        d.is_vec = true;
        d.q = bit(raw, 30) != 0;
        d.rd = static_cast<u8>(bits(raw, 4, 0));
        d.rn = static_cast<u8>(bits(raw, 9, 5));
        const bool is_load = bit(raw, 22) != 0;
        const bool post_idx = bit(raw, 23) != 0;
        d.addr_mode = post_idx ? AddrMode::PostIndex : AddrMode::Offset;
        if (post_idx) {
            d.rm = static_cast<u8>(bits(raw, 20, 16));  // 31 = immediate post-index
        }

        if (bit(raw, 24) == 0 && bit(raw, 21) == 0) {
            // Multiple structures (LD1..LD4 / ST1..ST4)
            d.elem_size = static_cast<u8>(bits(raw, 11, 10));
            const u32 opcode = bits(raw, 15, 12);
            switch (opcode) {
                case 0x0: d.reg_count = 4; d.op = is_load ? Opcode::SIMD_LD4_MULT : Opcode::SIMD_ST4_MULT; d.mnemonic = is_load ? "SIMD.LD4" : "SIMD.ST4"; break;
                case 0x2: d.reg_count = 4; d.op = is_load ? Opcode::SIMD_LD1_MULT : Opcode::SIMD_ST1_MULT; d.mnemonic = is_load ? "SIMD.LD1 (4reg)" : "SIMD.ST1 (4reg)"; break;
                case 0x4: d.reg_count = 3; d.op = is_load ? Opcode::SIMD_LD3_MULT : Opcode::SIMD_ST3_MULT; d.mnemonic = is_load ? "SIMD.LD3" : "SIMD.ST3"; break;
                case 0x6: d.reg_count = 3; d.op = is_load ? Opcode::SIMD_LD1_MULT : Opcode::SIMD_ST1_MULT; d.mnemonic = is_load ? "SIMD.LD1 (3reg)" : "SIMD.ST1 (3reg)"; break;
                case 0x7: d.reg_count = 1; d.op = is_load ? Opcode::SIMD_LD1_MULT : Opcode::SIMD_ST1_MULT; d.mnemonic = is_load ? "SIMD.LD1 (1reg)" : "SIMD.ST1 (1reg)"; break;
                case 0x8: d.reg_count = 2; d.op = is_load ? Opcode::SIMD_LD2_MULT : Opcode::SIMD_ST2_MULT; d.mnemonic = is_load ? "SIMD.LD2" : "SIMD.ST2"; break;
                case 0xA: d.reg_count = 2; d.op = is_load ? Opcode::SIMD_LD1_MULT : Opcode::SIMD_ST1_MULT; d.mnemonic = is_load ? "SIMD.LD1 (2reg)" : "SIMD.ST1 (2reg)"; break;
                default:  d.group = InsnGroup::Unknown; d.op = Opcode::Invalid; d.mnemonic = "UNKNOWN_SIMD_LDST_MULT"; break;
            }
            d.access_bytes = static_cast<u8>((d.q ? 16 : 8) * d.reg_count);
            return d;
        }
        if (bit(raw, 24) == 1) {
            // Single structure (LD1..LD4 single/replicate, ST1..ST4 single)
            const u32 R = bit(raw, 21);
            const u32 opcode = bits(raw, 15, 13);
            const u32 S_flag = bit(raw, 12);
            const u32 sz = bits(raw, 11, 10);
            if (is_load && (opcode == 0b110 || opcode == 0b111)) {
                d.elem_size = static_cast<u8>(sz);
                const bool three_or_four = (opcode == 0b111);
                if (!three_or_four && !R) { d.reg_count = 1; d.op = Opcode::SIMD_LD1R; d.mnemonic = "SIMD.LD1R"; }
                else if (!three_or_four && R) { d.reg_count = 2; d.op = Opcode::SIMD_LD2R; d.mnemonic = "SIMD.LD2R"; }
                else if (three_or_four && !R) { d.reg_count = 3; d.op = Opcode::SIMD_LD3R; d.mnemonic = "SIMD.LD3R"; }
                else { d.reg_count = 4; d.op = Opcode::SIMD_LD4R; d.mnemonic = "SIMD.LD4R"; }
            } else {
                const u32 scale = bits(raw, 15, 14);  // 0=B, 1=H, 2=S/D
                if (scale == 0) {
                    d.elem_size = 0;
                    d.elem_index = static_cast<u8>((d.q << 3) | (S_flag << 2) | sz);
                } else if (scale == 1) {
                    d.elem_size = 1;
                    d.elem_index = static_cast<u8>((d.q << 2) | (S_flag << 1) | (sz >> 1));
                } else if (scale == 2 && (sz & 1u) == 0) {
                    d.elem_size = 2;
                    d.elem_index = static_cast<u8>((d.q << 1) | S_flag);
                } else {
                    d.elem_size = 3;
                    d.elem_index = static_cast<u8>(d.q);
                }
                if ((opcode & 1u) == 0) {
                    if (R == 0) { d.reg_count = 1; d.op = is_load ? Opcode::SIMD_LD1_SINGLE : Opcode::SIMD_ST1_SINGLE; d.mnemonic = is_load ? "SIMD.LD1 (single)" : "SIMD.ST1 (single)"; }
                    else { d.reg_count = 2; d.op = is_load ? Opcode::SIMD_LD2_SINGLE : Opcode::SIMD_ST2_SINGLE; d.mnemonic = is_load ? "SIMD.LD2 (single)" : "SIMD.ST2 (single)"; }
                } else {
                    if (R == 0) { d.reg_count = 3; d.op = is_load ? Opcode::SIMD_LD3_SINGLE : Opcode::SIMD_ST3_SINGLE; d.mnemonic = is_load ? "SIMD.LD3 (single)" : "SIMD.ST3 (single)"; }
                    else { d.reg_count = 4; d.op = is_load ? Opcode::SIMD_LD4_SINGLE : Opcode::SIMD_ST4_SINGLE; d.mnemonic = is_load ? "SIMD.LD4 (single)" : "SIMD.ST4 (single)"; }
                }
            }
            d.access_bytes = static_cast<u8>((1u << d.elem_size) * d.reg_count);
            return d;
        }
    }

    // 2. Load/Store Exclusive & Ordered (bits[29:24] == 001000)
    if (bits(raw, 29, 24) == 0b001000) {
        const u32 o2 = bit(raw, 23);
        const u32 L = bit(raw, 22);
        const u32 o1 = bit(raw, 21);
        const u32 o0 = bit(raw, 15);
        const u32 size = bits(raw, 31, 30);

        d.rd = static_cast<u8>(bits(raw, 4, 0));    // Rt
        d.rn = static_cast<u8>(bits(raw, 9, 5));    // Rn (base)
        d.rm = static_cast<u8>(bits(raw, 14, 10));  // Rt2 (for pair)
        d.ra = static_cast<u8>(bits(raw, 20, 16));  // Rs (status reg for STXR/STLXR/STXP/STLXP)
        d.sf = (size == 3);
        d.access_bytes = static_cast<u8>(1u << size);
        d.addr_mode = AddrMode::Offset;

        if (o2 == 0) {
            d.is_exclusive = true;
            if (o1 == 0) {
                if (L == 0 && o0 == 0) { d.op = Opcode::STXR; d.mnemonic = (size == 0 ? "STXRB" : size == 1 ? "STXRH" : "STXR"); }
                else if (L == 0 && o0 == 1) { d.op = Opcode::STLXR; d.mnemonic = (size == 0 ? "STLXRB" : size == 1 ? "STLXRH" : "STLXR"); }
                else if (L == 1 && o0 == 0) { d.op = Opcode::LDXR; d.mnemonic = (size == 0 ? "LDXRB" : size == 1 ? "LDXRH" : "LDXR"); }
                else { d.op = Opcode::LDAXR; d.mnemonic = (size == 0 ? "LDAXRB" : size == 1 ? "LDAXRH" : "LDAXR"); }
            } else {
                d.sf = bit(raw, 30) != 0;
                d.access_bytes = d.sf ? 8 : 4;
                if (L == 0 && o0 == 0) { d.op = Opcode::STXP; d.mnemonic = "STXP"; }
                else if (L == 0 && o0 == 1) { d.op = Opcode::STLXP; d.mnemonic = "STLXP"; }
                else if (L == 1 && o0 == 0) { d.op = Opcode::LDXP; d.mnemonic = "LDXP"; }
                else { d.op = Opcode::LDAXP; d.mnemonic = "LDAXP"; }
            }
            return d;
        } else {
            if (o1 == 0) {
                if (L == 0 && o0 == 1) { d.op = Opcode::STLR; d.mnemonic = (size == 0 ? "STLRB" : size == 1 ? "STLRH" : "STLR"); }
                else if (L == 1 && o0 == 1) { d.op = Opcode::LDAR; d.mnemonic = (size == 0 ? "LDARB" : size == 1 ? "LDARH" : "LDAR"); }
                else if (L == 0 && o0 == 0) { d.op = Opcode::STLLR; d.mnemonic = "STLLR"; }
                else { d.op = Opcode::LDLAR; d.mnemonic = "LDLAR"; }
                return d;
            } else {
                d.group = InsnGroup::LseAtomic;
                d.op = Opcode::LSE_CAS;
                d.mnemonic = "CAS/CASP (LSE)";
                return d;
            }
        }
    }

    // 3. Load register (literal): bits[29:27] == 011, bits[25:24] == 00
    if (bits(raw, 29, 27) == 0b011 && bits(raw, 25, 24) == 0b00) {
        const u32 opc = bits(raw, 31, 30);
        d.rd = static_cast<u8>(bits(raw, 4, 0));
        d.addr_mode = AddrMode::Literal;
        d.imm = sign_extend(bits(raw, 23, 5), 19) << 2;
        d.uimm = static_cast<u64>(static_cast<i64>(pc) + d.imm);
        d.branch_target = d.uimm;
        if (op1 == 0) {
            switch (opc) {
                case 0: d.op = Opcode::LDR_LIT; d.sf = false; d.access_bytes = 4; d.mnemonic = "LDR (lit 32)"; break;
                case 1: d.op = Opcode::LDR_LIT; d.sf = true; d.access_bytes = 8; d.mnemonic = "LDR (lit 64)"; break;
                case 2: d.op = Opcode::LDRSW_LIT; d.sf = true; d.access_bytes = 4; d.mnemonic = "LDRSW (lit)"; break;
                case 3: d.op = Opcode::PRFM_LIT; d.access_bytes = 0; d.mnemonic = "PRFM (lit)"; break;
            }
        } else {
            d.is_vec = true;
            d.op = Opcode::LDR_SIMD_LIT;
            d.access_bytes = static_cast<u8>(4u << opc);  // 4=S, 8=D, 16=Q
            d.mnemonic = "LDR (SIMD lit)";
        }
        return d;
    }

    // 4. Load/Store Pair: bits[29:27] == 101
    if (bits(raw, 29, 27) == 0b101) {
        const u32 opc = bits(raw, 31, 30);
        const u32 L = bit(raw, 22);
        const u32 mode = bits(raw, 25, 23);
        d.rd = static_cast<u8>(bits(raw, 4, 0));    // Rt1
        d.rn = static_cast<u8>(bits(raw, 9, 5));    // Rn
        d.ra = static_cast<u8>(bits(raw, 14, 10));  // Rt2

        u32 scale = 2;
        if (op1 == 0) {
            scale = (opc == 2) ? 3u : 2u;
            d.sf = (opc == 2 || (opc == 1 && L == 1));
            d.access_bytes = static_cast<u8>(1u << scale);
        } else {
            d.is_vec = true;
            scale = 2u + opc;  // 0->4(S), 1->8(D), 2->16(Q)
            d.access_bytes = static_cast<u8>(1u << scale);
        }
        d.imm = sign_extend(bits(raw, 21, 15), 7) << scale;

        const bool non_temporal = (mode == 0b000);
        if (mode == 0b001) d.addr_mode = AddrMode::PostIndex;
        else if (mode == 0b011) d.addr_mode = AddrMode::PreIndex;
        else d.addr_mode = AddrMode::Offset;

        if (op1 == 0) {
            if (non_temporal) {
                d.op = L ? Opcode::LDNP : Opcode::STNP;
                d.mnemonic = L ? "LDNP" : "STNP";
            } else if (opc == 1 && L == 1) {
                d.op = Opcode::LDPSW;
                d.mnemonic = "LDPSW";
            } else {
                d.op = L ? Opcode::LDP : Opcode::STP;
                d.mnemonic = L ? "LDP" : "STP";
            }
        } else {
            if (non_temporal) {
                d.op = L ? Opcode::LDNP_SIMD : Opcode::STNP_SIMD;
                d.mnemonic = L ? "LDNP (SIMD)" : "STNP (SIMD)";
            } else {
                d.op = L ? Opcode::LDP_SIMD : Opcode::STP_SIMD;
                d.mnemonic = L ? "LDP (SIMD)" : "STP (SIMD)";
            }
        }
        return d;
    }

    // 5. Load/Store Single Register: bits[29:27] == 111
    if (bits(raw, 29, 27) == 0b111) {
        const u32 size = bits(raw, 31, 30);
        const u32 opc = bits(raw, 23, 22);

        // LSE atomic check
        if (op1 == 0 && bit(raw, 24) == 0 && bit(raw, 21) == 1 && op4 == 0b00) {
            d.group = InsnGroup::LseAtomic;
            d.op = Opcode::LSE_ATOMIC;
            d.mnemonic = "LSE_ATOMIC";
            return d;
        }

        d.rd = static_cast<u8>(bits(raw, 4, 0));
        d.rn = static_cast<u8>(bits(raw, 9, 5));

        u32 scale = size;
        if (op1 == 1 && opc >= 2 && size == 0) {
            scale = 4;  // 128-bit Q register
        }
        d.access_bytes = static_cast<u8>(1u << scale);

        if (bit(raw, 24) == 1) {
            // Unsigned immediate offset
            d.addr_mode = AddrMode::Offset;
            d.imm = static_cast<i64>(static_cast<u64>(bits(raw, 21, 10)) << scale);
        } else if (bit(raw, 21) == 0) {
            d.imm = sign_extend(bits(raw, 20, 12), 9);
            if (op4 == 0b01) d.addr_mode = AddrMode::PostIndex;
            else if (op4 == 0b11) d.addr_mode = AddrMode::PreIndex;
            else d.addr_mode = AddrMode::Offset;  // unscaled LDUR/STUR or unprivileged
        } else if (op4 == 0b10) {
            // Register offset: [Xn, Xm/Wm{, extend #shift}]
            d.addr_mode = AddrMode::RegOffset;
            d.rm = static_cast<u8>(bits(raw, 20, 16));
            d.extend_type = static_cast<ExtendType>(bits(raw, 15, 13));
            d.shift_amt = bit(raw, 12) ? static_cast<u8>(scale) : 0;
        }

        if (op1 == 0) {
            if (opc == 0b00) {
                switch (size) {
                    case 0: d.op = Opcode::STRB; d.sf = false; d.mnemonic = "STRB"; break;
                    case 1: d.op = Opcode::STRH; d.sf = false; d.mnemonic = "STRH"; break;
                    case 2: d.op = Opcode::STR;  d.sf = false; d.mnemonic = "STR (32)"; break;
                    case 3: d.op = Opcode::STR;  d.sf = true;  d.mnemonic = "STR (64)"; break;
                }
            } else if (opc == 0b01) {
                switch (size) {
                    case 0: d.op = Opcode::LDRB; d.sf = false; d.mnemonic = "LDRB"; break;
                    case 1: d.op = Opcode::LDRH; d.sf = false; d.mnemonic = "LDRH"; break;
                    case 2: d.op = Opcode::LDR;  d.sf = false; d.mnemonic = "LDR (32)"; break;
                    case 3: d.op = Opcode::LDR;  d.sf = true;  d.mnemonic = "LDR (64)"; break;
                }
            } else if (opc == 0b10) {
                switch (size) {
                    case 0: d.op = Opcode::LDRSB; d.sf = true; d.mnemonic = "LDRSB (64)"; break;
                    case 1: d.op = Opcode::LDRSH; d.sf = true; d.mnemonic = "LDRSH (64)"; break;
                    case 2: d.op = Opcode::LDRSW; d.sf = true; d.mnemonic = "LDRSW"; break;
                    case 3: d.op = Opcode::PRFM;  d.sf = true; d.access_bytes = 0; d.mnemonic = "PRFM"; break;
                }
            } else {
                switch (size) {
                    case 0: d.op = Opcode::LDRSB; d.sf = false; d.mnemonic = "LDRSB (32)"; break;
                    case 1: d.op = Opcode::LDRSH; d.sf = false; d.mnemonic = "LDRSH (32)"; break;
                    default: d.group = InsnGroup::Unknown; d.op = Opcode::Invalid; d.mnemonic = "UNKNOWN_LS_GPR"; break;
                }
            }
            return d;
        } else {
            d.is_vec = true;
            const bool is_load = (opc & 1u) != 0;
            d.op = is_load ? Opcode::LDR_SIMD : Opcode::STR_SIMD;
            switch (d.access_bytes) {
                case 1:  d.mnemonic = is_load ? "LDR (B8)" : "STR (B8)"; break;
                case 2:  d.mnemonic = is_load ? "LDR (H16)" : "STR (H16)"; break;
                case 4:  d.mnemonic = is_load ? "LDR (S32)" : "STR (S32)"; break;
                case 8:  d.mnemonic = is_load ? "LDR (D64)" : "STR (D64)"; break;
                case 16: d.mnemonic = is_load ? "LDR (Q128)" : "STR (Q128)"; break;
            }
            return d;
        }
    }

    d.group = InsnGroup::Unknown;
    d.mnemonic = "UNKNOWN_LS";
    return d;
}

DecodedInsn decode_dp_reg(u32 raw, u64 pc) {
    DecodedInsn d{};
    d.raw = raw;
    d.pc = pc;
    d.group = InsnGroup::DataProcReg;
    d.sf = bit(raw, 31) != 0;
    d.rd = static_cast<u8>(bits(raw, 4, 0));
    d.rn = static_cast<u8>(bits(raw, 9, 5));
    d.rm = static_cast<u8>(bits(raw, 20, 16));

    const u32 op0 = bit(raw, 30);
    const u32 op1 = bit(raw, 28);
    const u32 op2 = bits(raw, 24, 21);
    const u32 op3 = bits(raw, 15, 10);

    // Data-processing (2 source / 1 source)
    if (op1 == 1 && op2 == 0b0110) {
        if (op0 == 0) {
            switch (op3) {
                case 0b000010: d.op = Opcode::UDIV; d.mnemonic = "UDIV"; return d;
                case 0b000011: d.op = Opcode::SDIV; d.mnemonic = "SDIV"; return d;
                case 0b001000: d.op = Opcode::LSLV; d.mnemonic = "LSLV"; return d;
                case 0b001001: d.op = Opcode::LSRV; d.mnemonic = "LSRV"; return d;
                case 0b001010: d.op = Opcode::ASRV; d.mnemonic = "ASRV"; return d;
                case 0b001011: d.op = Opcode::RORV; d.mnemonic = "RORV"; return d;
                case 0b010000: case 0b010001: case 0b010010: case 0b010011:
                case 0b010100: case 0b010101: case 0b010110: case 0b010111:
                    d.op = Opcode::CRC32; d.mnemonic = "CRC32"; d.uimm = op3 & 7u; return d;
                default: break;
            }
        } else if (bits(raw, 20, 16) == 0) {
            switch (op3) {
                case 0b000000: d.op = Opcode::RBIT; d.mnemonic = "RBIT"; return d;
                case 0b000001: d.op = Opcode::REV16; d.mnemonic = "REV16"; return d;
                case 0b000010: d.op = d.sf ? Opcode::REV32 : Opcode::REV; d.mnemonic = d.sf ? "REV32" : "REV"; return d;
                case 0b000011: d.op = Opcode::REV; d.mnemonic = "REV"; return d;
                case 0b000100: d.op = Opcode::CLZ; d.mnemonic = "CLZ"; return d;
                case 0b000101: d.op = Opcode::CLS; d.mnemonic = "CLS"; return d;
                default: break;
            }
        }
    }

    // Logical (shifted register)
    if (op1 == 0 && (op2 & 0b1000) == 0) {
        d.shift_type = static_cast<ShiftType>(bits(raw, 23, 22));
        d.shift_amt = static_cast<u8>(bits(raw, 15, 10));
        const u32 opc = bits(raw, 30, 29);
        const u32 N = bit(raw, 21);
        switch ((opc << 1) | N) {
            case 0: d.op = Opcode::AND_REG;  d.mnemonic = "AND (reg)"; break;
            case 1: d.op = Opcode::BIC_REG;  d.mnemonic = "BIC (reg)"; break;
            case 2: d.op = Opcode::ORR_REG;  d.mnemonic = "ORR (reg)"; break;
            case 3: d.op = Opcode::ORN_REG;  d.mnemonic = "ORN (reg)"; break;
            case 4: d.op = Opcode::EOR_REG;  d.mnemonic = "EOR (reg)"; break;
            case 5: d.op = Opcode::EON_REG;  d.mnemonic = "EON (reg)"; break;
            case 6: d.op = Opcode::ANDS_REG; d.mnemonic = "ANDS (reg)"; d.set_flags = true; break;
            case 7: d.op = Opcode::BICS_REG; d.mnemonic = "BICS (reg)"; d.set_flags = true; break;
        }
        return d;
    }

    // Add/Subtract (shifted & extended register)
    if (op1 == 0 && (op2 & 0b1000) != 0) {
        const bool sub = bit(raw, 30) != 0;
        d.set_flags = bit(raw, 29) != 0;
        const bool ext = bit(raw, 21) != 0;
        if (!ext) {
            d.shift_type = static_cast<ShiftType>(bits(raw, 23, 22));
            d.shift_amt = static_cast<u8>(bits(raw, 15, 10));
            if (!sub && !d.set_flags) { d.op = Opcode::ADD_SHIFT; d.mnemonic = "ADD (shifted)"; }
            else if (!sub && d.set_flags) { d.op = Opcode::ADDS_SHIFT; d.mnemonic = "ADDS (shifted)"; }
            else if (sub && !d.set_flags) { d.op = Opcode::SUB_SHIFT; d.mnemonic = "SUB (shifted)"; }
            else { d.op = Opcode::SUBS_SHIFT; d.mnemonic = "SUBS (shifted)"; }
        } else {
            d.extend_type = static_cast<ExtendType>(bits(raw, 15, 13));
            d.shift_amt = static_cast<u8>(bits(raw, 12, 10));
            if (!sub && !d.set_flags) { d.op = Opcode::ADD_EXT; d.mnemonic = "ADD (ext)"; }
            else if (!sub && d.set_flags) { d.op = Opcode::ADDS_EXT; d.mnemonic = "ADDS (ext)"; }
            else if (sub && !d.set_flags) { d.op = Opcode::SUB_EXT; d.mnemonic = "SUB (ext)"; }
            else { d.op = Opcode::SUBS_EXT; d.mnemonic = "SUBS (ext)"; }
        }
        return d;
    }

    // Add/Subtract (with carry)
    if (op1 == 1 && op2 == 0b0000 && op3 == 0) {
        const bool sub = bit(raw, 30) != 0;
        d.set_flags = bit(raw, 29) != 0;
        if (!sub && !d.set_flags) { d.op = Opcode::ADC; d.mnemonic = "ADC"; }
        else if (!sub && d.set_flags) { d.op = Opcode::ADCS; d.mnemonic = "ADCS"; }
        else if (sub && !d.set_flags) { d.op = Opcode::SBC; d.mnemonic = "SBC"; }
        else { d.op = Opcode::SBCS; d.mnemonic = "SBCS"; }
        return d;
    }

    // Conditional compare (register & immediate)
    if (op1 == 1 && op2 == 0b0010) {
        const bool is_imm = bit(raw, 11) != 0;
        const bool is_ccmp = bit(raw, 30) != 0;
        d.cond = static_cast<Cond>(bits(raw, 15, 12));
        d.nzcv = static_cast<u8>(bits(raw, 3, 0));
        d.set_flags = true;
        if (is_imm) {
            d.uimm = bits(raw, 20, 16);
            d.op = is_ccmp ? Opcode::CCMP_IMM : Opcode::CCMN_IMM;
            d.mnemonic = is_ccmp ? "CCMP (imm)" : "CCMN (imm)";
        } else {
            d.op = is_ccmp ? Opcode::CCMP_REG : Opcode::CCMN_REG;
            d.mnemonic = is_ccmp ? "CCMP (reg)" : "CCMN (reg)";
        }
        return d;
    }

    // Conditional select
    if (op1 == 1 && op2 == 0b0100) {
        const u32 op = bit(raw, 30);
        const u32 o2 = bits(raw, 11, 10);
        d.cond = static_cast<Cond>(bits(raw, 15, 12));
        if (op == 0 && o2 == 0) { d.op = Opcode::CSEL; d.mnemonic = "CSEL"; }
        else if (op == 0 && o2 == 1) { d.op = Opcode::CSINC; d.mnemonic = "CSINC"; }
        else if (op == 1 && o2 == 0) { d.op = Opcode::CSINV; d.mnemonic = "CSINV"; }
        else if (op == 1 && o2 == 1) { d.op = Opcode::CSNEG; d.mnemonic = "CSNEG"; }
        else { d.group = InsnGroup::Unknown; d.op = Opcode::Invalid; d.mnemonic = "UNKNOWN_CSEL"; }
        return d;
    }

    // Data-processing (3 source)
    if (op1 == 1 && (op2 & 0b1000) != 0) {
        d.ra = static_cast<u8>(bits(raw, 14, 10));
        const u32 op31 = bits(raw, 23, 21);
        const u32 o0 = bit(raw, 15);
        switch ((op31 << 1) | o0) {
            case 0b0000: d.op = Opcode::MADD;   d.mnemonic = "MADD"; return d;
            case 0b0001: d.op = Opcode::MSUB;   d.mnemonic = "MSUB"; return d;
            case 0b0010: d.op = Opcode::SMADDL; d.mnemonic = "SMADDL"; return d;
            case 0b0011: d.op = Opcode::SMSUBL; d.mnemonic = "SMSUBL"; return d;
            case 0b0100: d.op = Opcode::SMULH;  d.mnemonic = "SMULH"; return d;
            case 0b1010: d.op = Opcode::UMADDL; d.mnemonic = "UMADDL"; return d;
            case 0b1011: d.op = Opcode::UMSUBL; d.mnemonic = "UMSUBL"; return d;
            case 0b1100: d.op = Opcode::UMULH;  d.mnemonic = "UMULH"; return d;
            default: break;
        }
    }

    d.group = InsnGroup::Unknown;
    d.mnemonic = "UNKNOWN_DP_REG";
    return d;
}

DecodedInsn decode_fp_simd(u32 raw, u64 pc) {
    DecodedInsn d{};
    d.raw = raw;
    d.pc = pc;
    d.rd = static_cast<u8>(bits(raw, 4, 0));
    d.rn = static_cast<u8>(bits(raw, 9, 5));
    d.rm = static_cast<u8>(bits(raw, 20, 16));
    d.is_vec = true;

    const u32 op0 = bits(raw, 31, 28);

    // 1. Cryptographic extensions
    if ((op0 == 0b0100 || op0 == 0b0101) && bit(raw, 24) == 0 && bits(raw, 21, 17) == 0b10100 && bits(raw, 11, 10) == 0b10) {
        d.group = InsnGroup::Crypto;
        d.op = Opcode::CRYPTO_AES;
        d.mnemonic = "CRYPTO_AES";
        return d;
    }
    if (op0 == 0b0101 && bits(raw, 24, 21) == 0b0000 && bit(raw, 15) == 0 && bits(raw, 14, 12) <= 6 && bits(raw, 11, 10) == 0) {
        d.group = InsnGroup::Crypto;
        d.op = Opcode::CRYPTO_SHA_3REG;
        d.mnemonic = "CRYPTO_SHA_3REG";
        return d;
    }
    if (op0 == 0b0101 && bits(raw, 24, 17) == 0b00101000 && bits(raw, 11, 10) == 0b10) {
        d.group = InsnGroup::Crypto;
        d.op = Opcode::CRYPTO_SHA_2REG;
        d.mnemonic = "CRYPTO_SHA_2REG";
        return d;
    }

    // 2. Scalar Floating-Point (bit[28] == 1, bit[30] == 0)
    if (bit(raw, 30) == 0 && bit(raw, 28) == 1) {
        d.group = InsnGroup::ScalarFp;
        d.sf = bit(raw, 31) != 0;
        const u32 ftype = bits(raw, 23, 22);  // 0=S(32), 1=D(64), 3=H(16)
        d.elem_size = (ftype == 0) ? 2 : (ftype == 1 ? 3 : 1);
        if (ftype == 0b11) d.is_fp16 = true;

        // 3-source FP: FMADD/FMSUB/FNMADD/FNMSUB
        if (bit(raw, 24) == 1) {
            d.ra = static_cast<u8>(bits(raw, 14, 10));
            const u32 o1 = bit(raw, 21);
            const u32 o0 = bit(raw, 15);
            if (!o1 && !o0) { d.op = Opcode::FMADD; d.mnemonic = "FMADD"; }
            else if (!o1 && o0) { d.op = Opcode::FMSUB; d.mnemonic = "FMSUB"; }
            else if (o1 && !o0) { d.op = Opcode::FNMADD; d.mnemonic = "FNMADD"; }
            else { d.op = Opcode::FNMSUB; d.mnemonic = "FNMSUB"; }
            return d;
        }

        // Fixed-point <-> FP conversion
        if (bit(raw, 21) == 0) {
            d.fbits = static_cast<u8>(64u - bits(raw, 15, 10));
            const u32 rmode = bits(raw, 20, 19);
            const u32 opcode = bits(raw, 18, 16);
            if (rmode == 0b00 && opcode == 0b010) { d.op = Opcode::SCVTF_FIXED; d.mnemonic = "SCVTF (fixed)"; }
            else if (rmode == 0b00 && opcode == 0b011) { d.op = Opcode::UCVTF_FIXED; d.mnemonic = "UCVTF (fixed)"; }
            else if (rmode == 0b11 && opcode == 0b000) { d.op = Opcode::FCVTZS_FIXED; d.mnemonic = "FCVTZS (fixed)"; }
            else if (rmode == 0b11 && opcode == 0b001) { d.op = Opcode::FCVTZU_FIXED; d.mnemonic = "FCVTZU (fixed)"; }
            else { d.group = InsnGroup::Unknown; d.op = Opcode::Invalid; d.mnemonic = "UNKNOWN_FP_FIXED"; }
            return d;
        }

        const u32 low10 = bits(raw, 15, 10);

        // Integer <-> FP conversion & FMOV (gpr <-> fp)
        if (low10 == 0b000000) {
            const u32 rmode = bits(raw, 20, 19);
            const u32 opcode = bits(raw, 18, 16);
            d.elem_index = static_cast<u8>(rmode);  // rmode==1 indicates upper 64 bits for FMOV Vd.D[1]
            if (opcode == 0b010 && rmode == 0) { d.op = Opcode::SCVTF_INT; d.mnemonic = "SCVTF (int)"; return d; }
            if (opcode == 0b011 && rmode == 0) { d.op = Opcode::UCVTF_INT; d.mnemonic = "UCVTF (int)"; return d; }
            if (opcode == 0b110 && (rmode == 0 || rmode == 1)) { d.op = Opcode::FMOV_FP_TO_GPR; d.mnemonic = "FMOV (fp->gpr)"; return d; }
            if (opcode == 0b111 && (rmode == 0 || rmode == 1)) { d.op = Opcode::FMOV_GPR_TO_FP; d.mnemonic = "FMOV (gpr->fp)"; return d; }
            if (opcode == 0b000) {
                switch (rmode) {
                    case 0: d.op = Opcode::FCVTNS; d.mnemonic = "FCVTNS"; return d;
                    case 1: d.op = Opcode::FCVTPS; d.mnemonic = "FCVTPS"; return d;
                    case 2: d.op = Opcode::FCVTMS; d.mnemonic = "FCVTMS"; return d;
                    case 3: d.op = Opcode::FCVTZS; d.mnemonic = "FCVTZS"; return d;
                }
            }
            if (opcode == 0b001) {
                switch (rmode) {
                    case 0: d.op = Opcode::FCVTNU; d.mnemonic = "FCVTNU"; return d;
                    case 1: d.op = Opcode::FCVTPU; d.mnemonic = "FCVTPU"; return d;
                    case 2: d.op = Opcode::FCVTMU; d.mnemonic = "FCVTMU"; return d;
                    case 3: d.op = Opcode::FCVTZU; d.mnemonic = "FCVTZU"; return d;
                }
            }
            if (opcode == 0b100 && rmode == 0) { d.op = Opcode::FCVTAS; d.mnemonic = "FCVTAS"; return d; }
            if (opcode == 0b101 && rmode == 0) { d.op = Opcode::FCVTAU; d.mnemonic = "FCVTAU"; return d; }
            d.group = InsnGroup::Unknown;
            d.mnemonic = "UNKNOWN_FP_CVT";
            return d;
        }

        // FP 1-source
        if (bits(raw, 14, 10) == 0b10000) {
            const u32 opc = bits(raw, 20, 15);
            switch (opc) {
                case 0b000000: d.op = Opcode::FMOV_REG; d.mnemonic = "FMOV (reg)"; return d;
                case 0b000001: d.op = Opcode::FABS;     d.mnemonic = "FABS"; return d;
                case 0b000010: d.op = Opcode::FNEG;     d.mnemonic = "FNEG"; return d;
                case 0b000011: d.op = Opcode::FSQRT;    d.mnemonic = "FSQRT"; return d;
                case 0b000100: case 0b000101: case 0b000111:
                    d.op = Opcode::FCVT; d.mnemonic = "FCVT";
                    d.uimm = opc & 3u;  // dst type: 0=S, 1=D, 3=H
                    return d;
                case 0b001000: d.op = Opcode::FRINTN; d.mnemonic = "FRINTN"; return d;
                case 0b001001: d.op = Opcode::FRINTP; d.mnemonic = "FRINTP"; return d;
                case 0b001010: d.op = Opcode::FRINTM; d.mnemonic = "FRINTM"; return d;
                case 0b001011: d.op = Opcode::FRINTZ; d.mnemonic = "FRINTZ"; return d;
                case 0b001100: d.op = Opcode::FRINTA; d.mnemonic = "FRINTA"; return d;
                case 0b001110: d.op = Opcode::FRINTX; d.mnemonic = "FRINTX"; return d;
                case 0b001111: d.op = Opcode::FRINTI; d.mnemonic = "FRINTI"; return d;
                default: d.group = InsnGroup::Unknown; d.mnemonic = "UNKNOWN_FP_1SRC"; return d;
            }
        }

        // FP compare
        if (bits(raw, 13, 10) == 0b1000) {
            const u32 opc = bits(raw, 4, 3);  // bit 4 = E, bit 3 = cmp with 0.0
            d.set_flags = true;
            d.uimm = (opc & 1u);  // 1 = compare against +0.0
            d.op = (opc & 2u) ? Opcode::FCMPE : Opcode::FCMP;
            d.mnemonic = (opc & 2u) ? "FCMPE" : "FCMP";
            return d;
        }

        // FP immediate
        if (bits(raw, 12, 10) == 0b100) {
            const u8 imm8 = static_cast<u8>(bits(raw, 20, 13));
            d.op = Opcode::FMOV_IMM;
            d.mnemonic = "FMOV (imm)";
            d.uimm = (ftype == 1) ? vfp_expand_imm64(imm8) : static_cast<u64>(vfp_expand_imm32(imm8));
            return d;
        }

        // FP conditional compare
        if (bits(raw, 11, 10) == 0b01) {
            d.cond = static_cast<Cond>(bits(raw, 15, 12));
            d.nzcv = static_cast<u8>(bits(raw, 3, 0));
            d.set_flags = true;
            d.op = bit(raw, 4) ? Opcode::FCCMPE : Opcode::FCCMP;
            d.mnemonic = bit(raw, 4) ? "FCCMPE" : "FCCMP";
            return d;
        }

        // FP 2-source
        if (bits(raw, 11, 10) == 0b10) {
            const u32 opc = bits(raw, 15, 12);
            switch (opc) {
                case 0b0000: d.op = Opcode::FMUL;   d.mnemonic = "FMUL"; return d;
                case 0b0001: d.op = Opcode::FDIV;   d.mnemonic = "FDIV"; return d;
                case 0b0010: d.op = Opcode::FADD;   d.mnemonic = "FADD"; return d;
                case 0b0011: d.op = Opcode::FSUB;   d.mnemonic = "FSUB"; return d;
                case 0b0100: d.op = Opcode::FMAX;   d.mnemonic = "FMAX"; return d;
                case 0b0101: d.op = Opcode::FMIN;   d.mnemonic = "FMIN"; return d;
                case 0b0110: d.op = Opcode::FMAXNM; d.mnemonic = "FMAXNM"; return d;
                case 0b0111: d.op = Opcode::FMINNM; d.mnemonic = "FMINNM"; return d;
                case 0b1000: d.op = Opcode::FNMUL;  d.mnemonic = "FNMUL"; return d;
                default: d.group = InsnGroup::Unknown; d.mnemonic = "UNKNOWN_FP_2SRC"; return d;
            }
        }

        // FP conditional select
        if (bits(raw, 11, 10) == 0b11) {
            d.cond = static_cast<Cond>(bits(raw, 15, 12));
            d.op = Opcode::FCSEL;
            d.mnemonic = "FCSEL";
            return d;
        }

        d.group = InsnGroup::Unknown;
        d.mnemonic = "UNKNOWN_SCALAR_FP";
        return d;
    }

    // 3. Advanced SIMD (NEON)
    const bool is_simd_scalar = (bit(raw, 28) == 1 && bit(raw, 30) == 1);
    const bool is_simd_vec = (bit(raw, 28) == 0);
    if (is_simd_vec || is_simd_scalar) {
        d.group = InsnGroup::SimdNeon;
        d.q = bit(raw, 30) != 0;
        d.is_second_part = d.q;
        const u32 U = bit(raw, 29);
        d.is_unsigned = (U != 0);
        d.elem_size = static_cast<u8>(bits(raw, 23, 22));

        if (is_simd_vec) {
            // Table lookup (TBL / TBX)
            if (bit(raw, 31) == 0 && U == 0 && bits(raw, 24, 21) == 0b0000 && bit(raw, 15) == 0 && bits(raw, 11, 10) == 0b00) {
                d.reg_count = static_cast<u8>(bits(raw, 14, 13) + 1);
                d.op = bit(raw, 12) ? Opcode::SIMD_TBX : Opcode::SIMD_TBL;
                d.mnemonic = bit(raw, 12) ? "SIMD.TBX" : "SIMD.TBL";
                return d;
            }
            // Permute
            if (bit(raw, 31) == 0 && U == 0 && bit(raw, 24) == 0 && bit(raw, 21) == 0 && bit(raw, 15) == 0 && bits(raw, 11, 10) == 0b10) {
                switch (bits(raw, 14, 12)) {
                    case 1: d.op = Opcode::SIMD_UZP1; d.mnemonic = "SIMD.UZP1"; return d;
                    case 2: d.op = Opcode::SIMD_TRN1; d.mnemonic = "SIMD.TRN1"; return d;
                    case 3: d.op = Opcode::SIMD_ZIP1; d.mnemonic = "SIMD.ZIP1"; return d;
                    case 5: d.op = Opcode::SIMD_UZP2; d.mnemonic = "SIMD.UZP2"; return d;
                    case 6: d.op = Opcode::SIMD_TRN2; d.mnemonic = "SIMD.TRN2"; return d;
                    case 7: d.op = Opcode::SIMD_ZIP2; d.mnemonic = "SIMD.ZIP2"; return d;
                    default: break;
                }
            }
            // Extract (EXT)
            if (bit(raw, 31) == 0 && U == 1 && bits(raw, 24, 21) == 0b0000 && bit(raw, 15) == 0 && bit(raw, 10) == 0) {
                d.op = Opcode::SIMD_EXT;
                d.mnemonic = "SIMD.EXT";
                d.elem_index = static_cast<u8>(bits(raw, 14, 11));
                return d;
            }
            // Copy (DUP, INS, UMOV, SMOV)
            if (bit(raw, 31) == 0 && bits(raw, 24, 21) == 0b0000 && bit(raw, 15) == 0 && bit(raw, 10) == 1) {
                const u32 imm5 = bits(raw, 20, 16);
                const u32 imm4 = bits(raw, 14, 11);
                const u32 tz = imm5 ? static_cast<u32>(std::countr_zero(imm5)) : 0u;
                d.elem_size = static_cast<u8>(tz);
                d.elem_index = static_cast<u8>(imm5 >> (tz + 1));
                if (U == 0) {
                    switch (imm4) {
                        case 0b0000: d.op = Opcode::SIMD_DUP_ELEM; d.mnemonic = "SIMD.DUP (elem)"; return d;
                        case 0b0001: d.op = Opcode::SIMD_DUP_GPR;  d.mnemonic = "SIMD.DUP (gpr)"; return d;
                        case 0b0101: d.op = Opcode::SIMD_SMOV; d.sf = d.q; d.mnemonic = "SIMD.SMOV"; return d;
                        case 0b0111: d.op = Opcode::SIMD_UMOV; d.sf = d.q; d.mnemonic = "SIMD.UMOV"; return d;
                        case 0b0011: d.op = Opcode::SIMD_INS_GPR;  d.mnemonic = "SIMD.INS (gpr)"; return d;
                        default: break;
                    }
                } else {
                    d.elem_index2 = static_cast<u8>(imm4 >> tz);
                    d.op = Opcode::SIMD_INS_ELEM;
                    d.mnemonic = "SIMD.INS (elem)";
                    return d;
                }
            }
            // Modified immediate (MOVI, MVNI, ORR, BIC, FMOV)
            if (bit(raw, 31) == 0 && bits(raw, 24, 19) == 0b100000 && bit(raw, 10) == 1) {
                const u32 cmode = bits(raw, 15, 12);
                const u32 o2 = bit(raw, 11);
                const u8 abcdefgh = static_cast<u8>((bits(raw, 18, 16) << 5) | bits(raw, 9, 5));
                d.simd_cmode = static_cast<u8>(cmode);
                d.uimm = adv_simd_expand_imm(U, cmode, abcdefgh);
                if (cmode == 0b1111 && o2 == 0) { d.op = Opcode::SIMD_FMOV_IMM; d.mnemonic = "SIMD.FMOV (imm)"; }
                else if (U == 0 && ((cmode & 0b1001) == 0b0001 || (cmode & 0b1101) == 0b1001)) { d.op = Opcode::SIMD_ORR_IMM; d.mnemonic = "SIMD.ORR (imm)"; }
                else if (U == 1 && ((cmode & 0b1001) == 0b0001 || (cmode & 0b1101) == 0b1001)) { d.op = Opcode::SIMD_BIC_IMM; d.mnemonic = "SIMD.BIC (imm)"; }
                else if (U == 1 && (cmode < 0b1110)) { d.op = Opcode::SIMD_MVNI; d.mnemonic = "SIMD.MVNI"; }
                else { d.op = Opcode::SIMD_MOVI; d.mnemonic = "SIMD.MOVI"; }
                return d;
            }
            // Shift by immediate
            if (bit(raw, 31) == 0 && bit(raw, 24) == 1 && bit(raw, 23) == 0 && bits(raw, 22, 19) != 0 && bit(raw, 10) == 1) {
                const u32 immh = bits(raw, 22, 19);
                const u32 immb = bits(raw, 18, 16);
                const u32 opcode = bits(raw, 15, 11);
                d.uimm = (immh << 3) | immb;  // Raw immh:immb for exact shift computation in lifter
                if (immh & 8u) d.elem_size = 3;
                else if (immh & 4u) d.elem_size = 2;
                else if (immh & 2u) d.elem_size = 1;
                else d.elem_size = 0;
                switch (opcode) {
                    case 0b00000: d.op = U ? Opcode::SIMD_USHR : Opcode::SIMD_SSHR; d.mnemonic = U ? "SIMD.USHR" : "SIMD.SSHR"; return d;
                    case 0b00010: d.op = U ? Opcode::SIMD_USRA : Opcode::SIMD_SSRA; d.mnemonic = U ? "SIMD.USRA" : "SIMD.SSRA"; return d;
                    case 0b00100: d.op = U ? Opcode::SIMD_URSHR : Opcode::SIMD_SRSHR; d.mnemonic = U ? "SIMD.URSHR" : "SIMD.SRSHR"; return d;
                    case 0b00110: d.op = U ? Opcode::SIMD_URSRA : Opcode::SIMD_SRSRA; d.mnemonic = U ? "SIMD.URSRA" : "SIMD.SRSRA"; return d;
                    case 0b01000: d.op = Opcode::SIMD_SRI; d.mnemonic = "SIMD.SRI"; return d;
                    case 0b01010: d.op = U ? Opcode::SIMD_SLI : Opcode::SIMD_SHL; d.mnemonic = U ? "SIMD.SLI" : "SIMD.SHL"; return d;
                    case 0b01100: d.op = Opcode::SIMD_SQSHLU_IMM; d.mnemonic = "SIMD.SQSHLU"; return d;
                    case 0b01110: d.op = U ? Opcode::SIMD_UQSHL_IMM : Opcode::SIMD_SQSHL_IMM; d.mnemonic = U ? "SIMD.UQSHL (imm)" : "SIMD.SQSHL (imm)"; return d;
                    case 0b10000: d.op = U ? Opcode::SIMD_SQSHRUN : Opcode::SIMD_SHRN; d.mnemonic = U ? "SIMD.SQSHRUN" : "SIMD.SHRN"; return d;
                    case 0b10001: d.op = U ? Opcode::SIMD_SQRSHRUN : Opcode::SIMD_RSHRN; d.mnemonic = U ? "SIMD.SQRSHRUN" : "SIMD.RSHRN"; return d;
                    case 0b10010: d.op = U ? Opcode::SIMD_UQSHRN : Opcode::SIMD_SQSHRN; d.mnemonic = U ? "SIMD.UQSHRN" : "SIMD.SQSHRN"; return d;
                    case 0b10011: d.op = U ? Opcode::SIMD_UQRSHRN : Opcode::SIMD_SQRSHRN; d.mnemonic = U ? "SIMD.UQRSHRN" : "SIMD.SQRSHRN"; return d;
                    case 0b10100: d.op = U ? Opcode::SIMD_USHLL : Opcode::SIMD_SSHLL; d.mnemonic = U ? "SIMD.USHLL" : "SIMD.SSHLL"; return d;
                    case 0b11100: d.op = U ? Opcode::SIMD_UCVTF_FIXED : Opcode::SIMD_SCVTF_FIXED; d.mnemonic = U ? "SIMD.UCVTF (fixed)" : "SIMD.SCVTF (fixed)"; return d;
                    case 0b11111: d.op = U ? Opcode::SIMD_FCVTZU_FIXED : Opcode::SIMD_FCVTZS_FIXED; d.mnemonic = U ? "SIMD.FCVTZU (fixed)" : "SIMD.FCVTZS (fixed)"; return d;
                    default: break;
                }
            }
            // Vector x indexed element
            if (bit(raw, 31) == 0 && bit(raw, 24) == 1 && bit(raw, 10) == 0) {
                const u32 sz = bits(raw, 23, 22);
                const u32 L = bit(raw, 21);
                const u32 M = bit(raw, 20);
                const u32 H = bit(raw, 11);
                const u32 opcode = bits(raw, 15, 12);
                const bool is_fp = (opcode == 0x1 || opcode == 0x5 || opcode == 0x9);
                if (is_fp) {
                    const u32 sz_lo = bit(raw, 22);  // 0=S(32), 1=D(64)
                    d.elem_size = sz_lo ? 3 : 2;
                    d.rm = static_cast<u8>(bits(raw, 20, 16));  // 5-bit Vm for FP32/FP64
                    d.elem_index = sz_lo ? static_cast<u8>(H) : static_cast<u8>((H << 1) | L);
                } else {
                    d.elem_size = static_cast<u8>(sz);
                    if (sz == 1) {
                        d.rm = static_cast<u8>(bits(raw, 19, 16));  // V0..V15
                        d.elem_index = static_cast<u8>((H << 2) | (L << 1) | M);
                    } else {
                        d.rm = static_cast<u8>(bits(raw, 20, 16));  // V0..V31
                        d.elem_index = static_cast<u8>((H << 1) | L);
                    }
                }
                switch (opcode) {
                    case 0x0: d.op = Opcode::SIMD_MLA_ELEM; d.mnemonic = "SIMD.MLA (elem)"; return d;
                    case 0x1: d.op = Opcode::SIMD_FMLA_ELEM; d.mnemonic = "SIMD.FMLA (elem)"; return d;
                    case 0x2: d.op = U ? Opcode::SIMD_UMLAL_ELEM : Opcode::SIMD_SMLAL_ELEM; d.mnemonic = U ? "SIMD.UMLAL (elem)" : "SIMD.SMLAL (elem)"; return d;
                    case 0x3: d.op = Opcode::SIMD_SQDMLAL_ELEM; d.mnemonic = "SIMD.SQDMLAL (elem)"; return d;
                    case 0x4: d.op = Opcode::SIMD_MLS_ELEM; d.mnemonic = "SIMD.MLS (elem)"; return d;
                    case 0x5: d.op = Opcode::SIMD_FMLS_ELEM; d.mnemonic = "SIMD.FMLS (elem)"; return d;
                    case 0x6: d.op = U ? Opcode::SIMD_UMLSL_ELEM : Opcode::SIMD_SMLSL_ELEM; d.mnemonic = U ? "SIMD.UMLSL (elem)" : "SIMD.SMLSL (elem)"; return d;
                    case 0x7: d.op = Opcode::SIMD_SQDMLSL_ELEM; d.mnemonic = "SIMD.SQDMLSL (elem)"; return d;
                    case 0x8: d.op = Opcode::SIMD_MUL_ELEM; d.mnemonic = "SIMD.MUL (elem)"; return d;
                    case 0x9: d.op = U ? Opcode::SIMD_FMULX_ELEM : Opcode::SIMD_FMUL_ELEM; d.mnemonic = U ? "SIMD.FMULX (elem)" : "SIMD.FMUL (elem)"; return d;
                    case 0xA: d.op = U ? Opcode::SIMD_UMULL_ELEM : Opcode::SIMD_SMULL_ELEM; d.mnemonic = U ? "SIMD.UMULL (elem)" : "SIMD.SMULL (elem)"; return d;
                    case 0xB: d.op = Opcode::SIMD_SQDMULL_ELEM; d.mnemonic = "SIMD.SQDMULL (elem)"; return d;
                    case 0xC: d.op = Opcode::SIMD_SQDMULH_ELEM; d.mnemonic = "SIMD.SQDMULH (elem)"; return d;
                    case 0xD: d.op = Opcode::SIMD_SQRDMULH_ELEM; d.mnemonic = "SIMD.SQRDMULH (elem)"; return d;
                    default: break;
                }
            }
            // Three same
            if (bit(raw, 31) == 0 && bit(raw, 24) == 0 && bit(raw, 21) == 1 && bit(raw, 10) == 1) {
                const u32 opcode = bits(raw, 15, 11);
                const u32 sz_hi = bit(raw, 23);
                const u32 sz_lo = bit(raw, 22);
                switch (opcode) {
                    case 0b00000: d.op = U ? Opcode::SIMD_UHADD : Opcode::SIMD_SHADD; d.mnemonic = U ? "SIMD.UHADD" : "SIMD.SHADD"; return d;
                    case 0b00001: d.op = U ? Opcode::SIMD_UQADD : Opcode::SIMD_SQADD; d.mnemonic = U ? "SIMD.UQADD" : "SIMD.SQADD"; return d;
                    case 0b00010: d.op = U ? Opcode::SIMD_URHADD : Opcode::SIMD_SRHADD; d.mnemonic = U ? "SIMD.URHADD" : "SIMD.SRHADD"; return d;
                    case 0b00011: {
                        const u32 sz = bits(raw, 23, 22);
                        if (U == 0) {
                            if (sz == 0) { d.op = Opcode::SIMD_AND; d.mnemonic = "SIMD.AND"; }
                            else if (sz == 1) { d.op = Opcode::SIMD_BIC; d.mnemonic = "SIMD.BIC"; }
                            else if (sz == 2) { d.op = Opcode::SIMD_ORR; d.mnemonic = "SIMD.ORR"; }
                            else { d.op = Opcode::SIMD_ORN; d.mnemonic = "SIMD.ORN"; }
                        } else {
                            if (sz == 0) { d.op = Opcode::SIMD_EOR; d.mnemonic = "SIMD.EOR"; }
                            else if (sz == 1) { d.op = Opcode::SIMD_BSL; d.mnemonic = "SIMD.BSL"; }
                            else if (sz == 2) { d.op = Opcode::SIMD_BIT; d.mnemonic = "SIMD.BIT"; }
                            else { d.op = Opcode::SIMD_BIF; d.mnemonic = "SIMD.BIF"; }
                        }
                        return d;
                    }
                    case 0b00100: d.op = U ? Opcode::SIMD_UHSUB : Opcode::SIMD_SHSUB; d.mnemonic = U ? "SIMD.UHSUB" : "SIMD.SHSUB"; return d;
                    case 0b00101: d.op = U ? Opcode::SIMD_UQSUB : Opcode::SIMD_SQSUB; d.mnemonic = U ? "SIMD.UQSUB" : "SIMD.SQSUB"; return d;
                    case 0b00110: d.op = U ? Opcode::SIMD_CMHI : Opcode::SIMD_CMGT; d.mnemonic = U ? "SIMD.CMHI" : "SIMD.CMGT"; return d;
                    case 0b00111: d.op = U ? Opcode::SIMD_CMHS : Opcode::SIMD_CMGE; d.mnemonic = U ? "SIMD.CMHS" : "SIMD.CMGE"; return d;
                    case 0b01000: d.op = U ? Opcode::SIMD_USHL : Opcode::SIMD_SSHL; d.mnemonic = U ? "SIMD.USHL" : "SIMD.SSHL"; return d;
                    case 0b01001: d.op = U ? Opcode::SIMD_UQSHL : Opcode::SIMD_SQSHL; d.mnemonic = U ? "SIMD.UQSHL" : "SIMD.SQSHL"; return d;
                    case 0b01010: d.op = U ? Opcode::SIMD_URSHL : Opcode::SIMD_SRSHL; d.mnemonic = U ? "SIMD.URSHL" : "SIMD.SRSHL"; return d;
                    case 0b01011: d.op = U ? Opcode::SIMD_UQRSHL : Opcode::SIMD_SQRSHL; d.mnemonic = U ? "SIMD.UQRSHL" : "SIMD.SQRSHL"; return d;
                    case 0b01100: d.op = U ? Opcode::SIMD_UMAX : Opcode::SIMD_SMAX; d.mnemonic = U ? "SIMD.UMAX" : "SIMD.SMAX"; return d;
                    case 0b01101: d.op = U ? Opcode::SIMD_UMIN : Opcode::SIMD_SMIN; d.mnemonic = U ? "SIMD.UMIN" : "SIMD.SMIN"; return d;
                    case 0b01110: d.op = U ? Opcode::SIMD_UABD : Opcode::SIMD_SABD; d.mnemonic = U ? "SIMD.UABD" : "SIMD.SABD"; return d;
                    case 0b01111: d.op = U ? Opcode::SIMD_UABA : Opcode::SIMD_SABA; d.mnemonic = U ? "SIMD.UABA" : "SIMD.SABA"; return d;
                    case 0b10000: d.op = U ? Opcode::SIMD_SUB : Opcode::SIMD_ADD; d.mnemonic = U ? "SIMD.SUB" : "SIMD.ADD"; return d;
                    case 0b10001: d.op = U ? Opcode::SIMD_CMEQ : Opcode::SIMD_CMTST; d.mnemonic = U ? "SIMD.CMEQ" : "SIMD.CMTST"; return d;
                    case 0b10010: d.op = U ? Opcode::SIMD_MLS : Opcode::SIMD_MLA; d.mnemonic = U ? "SIMD.MLS" : "SIMD.MLA"; return d;
                    case 0b10011: d.op = U ? Opcode::SIMD_PMUL : Opcode::SIMD_MUL; d.mnemonic = U ? "SIMD.PMUL" : "SIMD.MUL"; return d;
                    case 0b10100: d.op = U ? Opcode::SIMD_UMAXP : Opcode::SIMD_SMAXP; d.mnemonic = U ? "SIMD.UMAXP" : "SIMD.SMAXP"; return d;
                    case 0b10101: d.op = U ? Opcode::SIMD_UMINP : Opcode::SIMD_SMINP; d.mnemonic = U ? "SIMD.UMINP" : "SIMD.SMINP"; return d;
                    case 0b10110: d.op = U ? Opcode::SIMD_SQRDMULH : Opcode::SIMD_SQDMULH; d.mnemonic = U ? "SIMD.SQRDMULH" : "SIMD.SQDMULH"; return d;
                    case 0b10111: d.op = Opcode::SIMD_ADDP; d.mnemonic = "SIMD.ADDP"; return d;
                    case 0b11000:
                        d.elem_size = sz_lo ? 3 : 2;
                        d.op = U ? (sz_hi ? Opcode::SIMD_FMINNMP : Opcode::SIMD_FMAXNMP) : (sz_hi ? Opcode::SIMD_FMINNM : Opcode::SIMD_FMAXNM);
                        d.mnemonic = U ? (sz_hi ? "SIMD.FMINNMP" : "SIMD.FMAXNMP") : (sz_hi ? "SIMD.FMINNM" : "SIMD.FMAXNM");
                        return d;
                    case 0b11001:
                        d.elem_size = sz_lo ? 3 : 2;
                        d.op = sz_hi ? Opcode::SIMD_FMLS : Opcode::SIMD_FMLA;
                        d.mnemonic = sz_hi ? "SIMD.FMLS" : "SIMD.FMLA";
                        return d;
                    case 0b11010:
                        d.elem_size = sz_lo ? 3 : 2;
                        d.op = U ? (sz_hi ? Opcode::SIMD_FABD : Opcode::SIMD_FADDP) : (sz_hi ? Opcode::SIMD_FSUB : Opcode::SIMD_FADD);
                        d.mnemonic = U ? (sz_hi ? "SIMD.FABD" : "SIMD.FADDP") : (sz_hi ? "SIMD.FSUB" : "SIMD.FADD");
                        return d;
                    case 0b11011:
                        d.elem_size = sz_lo ? 3 : 2;
                        d.op = sz_hi ? Opcode::SIMD_FMULX : Opcode::SIMD_FMUL;
                        d.mnemonic = sz_hi ? "SIMD.FMULX" : "SIMD.FMUL";
                        return d;
                    case 0b11100:
                        d.elem_size = sz_lo ? 3 : 2;
                        d.op = U ? (sz_hi ? Opcode::SIMD_FCMGT : Opcode::SIMD_FCMGE) : Opcode::SIMD_FCMEQ;
                        d.mnemonic = U ? (sz_hi ? "SIMD.FCMGT" : "SIMD.FCMGE") : "SIMD.FCMEQ";
                        return d;
                    case 0b11101:
                        d.elem_size = sz_lo ? 3 : 2;
                        d.op = sz_hi ? Opcode::SIMD_FACGT : Opcode::SIMD_FACGE;
                        d.mnemonic = sz_hi ? "SIMD.FACGT" : "SIMD.FACGE";
                        return d;
                    case 0b11110:
                        d.elem_size = sz_lo ? 3 : 2;
                        d.op = U ? (sz_hi ? Opcode::SIMD_FMINP : Opcode::SIMD_FMAXP) : (sz_hi ? Opcode::SIMD_FMIN : Opcode::SIMD_FMAX);
                        d.mnemonic = U ? (sz_hi ? "SIMD.FMINP" : "SIMD.FMAXP") : (sz_hi ? "SIMD.FMIN" : "SIMD.FMAX");
                        return d;
                    case 0b11111:
                        d.elem_size = sz_lo ? 3 : 2;
                        d.op = U ? Opcode::SIMD_FDIV : (sz_hi ? Opcode::SIMD_FRSQRTS : Opcode::SIMD_FRECPS);
                        d.mnemonic = U ? "SIMD.FDIV" : (sz_hi ? "SIMD.FRSQRTS" : "SIMD.FRECPS");
                        return d;
                }
            }
            // Three different
            if (bit(raw, 31) == 0 && bit(raw, 24) == 0 && bit(raw, 21) == 1 && bits(raw, 11, 10) == 0b00) {
                const u32 opcode = bits(raw, 15, 12);
                switch (opcode) {
                    case 0x0: d.op = U ? Opcode::SIMD_UADDL : Opcode::SIMD_SADDL; d.mnemonic = U ? "SIMD.UADDL" : "SIMD.SADDL"; return d;
                    case 0x1: d.op = U ? Opcode::SIMD_UADDW : Opcode::SIMD_SADDW; d.mnemonic = U ? "SIMD.UADDW" : "SIMD.SADDW"; return d;
                    case 0x2: d.op = U ? Opcode::SIMD_USUBL : Opcode::SIMD_SSUBL; d.mnemonic = U ? "SIMD.USUBL" : "SIMD.SSUBL"; return d;
                    case 0x3: d.op = U ? Opcode::SIMD_USUBW : Opcode::SIMD_SSUBW; d.mnemonic = U ? "SIMD.USUBW" : "SIMD.SSUBW"; return d;
                    case 0x4: d.op = U ? Opcode::SIMD_RADDHN : Opcode::SIMD_ADDHN; d.mnemonic = U ? "SIMD.RADDHN" : "SIMD.ADDHN"; return d;
                    case 0x5: d.op = U ? Opcode::SIMD_UABAL : Opcode::SIMD_SABAL; d.mnemonic = U ? "SIMD.UABAL" : "SIMD.SABAL"; return d;
                    case 0x6: d.op = U ? Opcode::SIMD_RSUBHN : Opcode::SIMD_SUBHN; d.mnemonic = U ? "SIMD.RSUBHN" : "SIMD.SUBHN"; return d;
                    case 0x7: d.op = U ? Opcode::SIMD_UABDL : Opcode::SIMD_SABDL; d.mnemonic = U ? "SIMD.UABDL" : "SIMD.SABDL"; return d;
                    case 0x8: d.op = U ? Opcode::SIMD_UMLAL : Opcode::SIMD_SMLAL; d.mnemonic = U ? "SIMD.UMLAL" : "SIMD.SMLAL"; return d;
                    case 0x9: d.op = Opcode::SIMD_SQDMLAL; d.mnemonic = "SIMD.SQDMLAL"; return d;
                    case 0xA: d.op = U ? Opcode::SIMD_UMLSL : Opcode::SIMD_SMLSL; d.mnemonic = U ? "SIMD.UMLSL" : "SIMD.SMLSL"; return d;
                    case 0xB: d.op = Opcode::SIMD_SQDMLSL; d.mnemonic = "SIMD.SQDMLSL"; return d;
                    case 0xC: d.op = U ? Opcode::SIMD_UMULL : Opcode::SIMD_SMULL; d.mnemonic = U ? "SIMD.UMULL" : "SIMD.SMULL"; return d;
                    case 0xD: d.op = Opcode::SIMD_SQDMULL; d.mnemonic = "SIMD.SQDMULL"; return d;
                    case 0xE: d.op = Opcode::SIMD_PMULL; d.mnemonic = "SIMD.PMULL"; return d;
                    default: break;
                }
            }
            // Two-reg misc
            if (bit(raw, 31) == 0 && bit(raw, 24) == 0 && bits(raw, 21, 17) == 0b10000 && bits(raw, 11, 10) == 0b10) {
                const u32 opcode = bits(raw, 16, 12);
                const u32 sz_hi = bit(raw, 23);
                const u32 sz_lo = bit(raw, 22);
                switch (opcode) {
                    case 0x00: d.op = U ? Opcode::SIMD_REV32 : Opcode::SIMD_REV64; d.mnemonic = U ? "SIMD.REV32" : "SIMD.REV64"; return d;
                    case 0x01: d.op = Opcode::SIMD_REV16; d.mnemonic = "SIMD.REV16"; return d;
                    case 0x02: d.op = U ? Opcode::SIMD_UADDLP : Opcode::SIMD_SADDLP; d.mnemonic = U ? "SIMD.UADDLP" : "SIMD.SADDLP"; return d;
                    case 0x03: d.op = U ? Opcode::SIMD_USQADD : Opcode::SIMD_SUQADD; d.mnemonic = U ? "SIMD.USQADD" : "SIMD.SUQADD"; return d;
                    case 0x04: d.op = U ? Opcode::SIMD_CLZ : Opcode::SIMD_CLS; d.mnemonic = U ? "SIMD.CLZ" : "SIMD.CLS"; return d;
                    case 0x05:
                        if (U == 0) { d.op = Opcode::SIMD_CNT; d.mnemonic = "SIMD.CNT"; }
                        else if (bits(raw, 23, 22) == 0) { d.op = Opcode::SIMD_NOT; d.mnemonic = "SIMD.NOT"; }
                        else { d.op = Opcode::SIMD_RBIT; d.mnemonic = "SIMD.RBIT"; }
                        return d;
                    case 0x06: d.op = U ? Opcode::SIMD_UADALP : Opcode::SIMD_SADALP; d.mnemonic = U ? "SIMD.UADALP" : "SIMD.SADALP"; return d;
                    case 0x07: d.op = U ? Opcode::SIMD_SQNEG : Opcode::SIMD_SQABS; d.mnemonic = U ? "SIMD.SQNEG" : "SIMD.SQABS"; return d;
                    case 0x08: d.op = U ? Opcode::SIMD_CMGE0 : Opcode::SIMD_CMGT0; d.mnemonic = U ? "SIMD.CMGE0" : "SIMD.CMGT0"; return d;
                    case 0x09: d.op = U ? Opcode::SIMD_CMLE0 : Opcode::SIMD_CMEQ0; d.mnemonic = U ? "SIMD.CMLE0" : "SIMD.CMEQ0"; return d;
                    case 0x0A: d.op = Opcode::SIMD_CMLT0; d.mnemonic = "SIMD.CMLT0"; return d;
                    case 0x0B: d.op = U ? Opcode::SIMD_NEG : Opcode::SIMD_ABS; d.mnemonic = U ? "SIMD.NEG" : "SIMD.ABS"; return d;
                    case 0x0C: d.elem_size = sz_lo ? 3 : 2; d.op = U ? Opcode::SIMD_FCMGE0 : Opcode::SIMD_FCMGT0; d.mnemonic = U ? "SIMD.FCMGE0" : "SIMD.FCMGT0"; return d;
                    case 0x0D: d.elem_size = sz_lo ? 3 : 2; d.op = U ? Opcode::SIMD_FCMLE0 : Opcode::SIMD_FCMEQ0; d.mnemonic = U ? "SIMD.FCMLE0" : "SIMD.FCMEQ0"; return d;
                    case 0x0E: d.elem_size = sz_lo ? 3 : 2; d.op = Opcode::SIMD_FCMLT0; d.mnemonic = "SIMD.FCMLT0"; return d;
                    case 0x0F: d.elem_size = sz_lo ? 3 : 2; d.op = U ? Opcode::SIMD_FNEG : Opcode::SIMD_FABS; d.mnemonic = U ? "SIMD.FNEG" : "SIMD.FABS"; return d;
                    case 0x12: d.op = U ? Opcode::SIMD_SQXTUN : Opcode::SIMD_XTN; d.mnemonic = U ? "SIMD.SQXTUN" : "SIMD.XTN"; return d;
                    case 0x13: d.op = Opcode::SIMD_SHLL; d.mnemonic = "SIMD.SHLL"; return d;
                    case 0x14: d.op = U ? Opcode::SIMD_UQXTN : Opcode::SIMD_SQXTN; d.mnemonic = U ? "SIMD.UQXTN" : "SIMD.SQXTN"; return d;
                    case 0x16: d.op = U ? Opcode::SIMD_FCVTXN : Opcode::SIMD_FCVTN; d.mnemonic = U ? "SIMD.FCVTXN" : "SIMD.FCVTN"; return d;
                    case 0x17: d.op = Opcode::SIMD_FCVTL; d.mnemonic = "SIMD.FCVTL"; return d;
                    case 0x18:
                        d.elem_size = sz_lo ? 3 : 2;
                        if (!U && !sz_hi) { d.op = Opcode::SIMD_FRINTN; d.mnemonic = "SIMD.FRINTN"; }
                        else if (!U && sz_hi) { d.op = Opcode::SIMD_FRINTM; d.mnemonic = "SIMD.FRINTM"; }
                        else if (U && !sz_hi) { d.op = Opcode::SIMD_FRINTA; d.mnemonic = "SIMD.FRINTA"; }
                        else { d.op = Opcode::SIMD_FRINTX; d.mnemonic = "SIMD.FRINTX"; }
                        return d;
                    case 0x19:
                        d.elem_size = sz_lo ? 3 : 2;
                        if (!U && !sz_hi) { d.op = Opcode::SIMD_FRINTP; d.mnemonic = "SIMD.FRINTP"; }
                        else if (!U && sz_hi) { d.op = Opcode::SIMD_FRINTZ; d.mnemonic = "SIMD.FRINTZ"; }
                        else { d.op = Opcode::SIMD_FRINTI; d.mnemonic = "SIMD.FRINTI"; }
                        return d;
                    case 0x1A:
                        d.elem_size = sz_lo ? 3 : 2;
                        if (!U && !sz_hi) { d.op = Opcode::SIMD_FCVTNS; d.mnemonic = "SIMD.FCVTNS"; }
                        else if (!U && sz_hi) { d.op = Opcode::SIMD_FCVTMS; d.mnemonic = "SIMD.FCVTMS"; }
                        else if (U && !sz_hi) { d.op = Opcode::SIMD_FCVTNU; d.mnemonic = "SIMD.FCVTNU"; }
                        else { d.op = Opcode::SIMD_FCVTMU; d.mnemonic = "SIMD.FCVTMU"; }
                        return d;
                    case 0x1B:
                        d.elem_size = sz_lo ? 3 : 2;
                        if (!U && !sz_hi) { d.op = Opcode::SIMD_FCVTPS; d.mnemonic = "SIMD.FCVTPS"; }
                        else if (!U && sz_hi) { d.op = Opcode::SIMD_FCVTZS; d.mnemonic = "SIMD.FCVTZS"; }
                        else if (U && !sz_hi) { d.op = Opcode::SIMD_FCVTPU; d.mnemonic = "SIMD.FCVTPU"; }
                        else { d.op = Opcode::SIMD_FCVTZU; d.mnemonic = "SIMD.FCVTZU"; }
                        return d;
                    case 0x1C:
                        d.elem_size = sz_lo ? 3 : 2;
                        d.op = U ? Opcode::SIMD_FCVTAU : Opcode::SIMD_FCVTAS;
                        d.mnemonic = U ? "SIMD.FCVTAU" : "SIMD.FCVTAS";
                        return d;
                    case 0x1D:
                        d.elem_size = sz_lo ? 3 : 2;
                        d.op = U ? Opcode::SIMD_UCVTF : Opcode::SIMD_SCVTF;
                        d.mnemonic = U ? "SIMD.UCVTF" : "SIMD.SCVTF";
                        return d;
                    case 0x1E:
                        d.elem_size = sz_lo ? 3 : 2;
                        d.op = U ? Opcode::SIMD_URSQRTE : Opcode::SIMD_URECPE;
                        d.mnemonic = U ? "SIMD.URSQRTE" : "SIMD.URECPE";
                        return d;
                    case 0x1F:
                        d.elem_size = sz_lo ? 3 : 2;
                        if (!U && sz_hi) { d.op = Opcode::SIMD_FRECPE; d.mnemonic = "SIMD.FRECPE"; }
                        else if (U && !sz_hi) { d.op = Opcode::SIMD_FRSQRTE; d.mnemonic = "SIMD.FRSQRTE"; }
                        else { d.op = Opcode::SIMD_FSQRT; d.mnemonic = "SIMD.FSQRT"; }
                        return d;
                    default: break;
                }
            }
            // Across lanes
            if (bit(raw, 31) == 0 && bit(raw, 24) == 0 && bits(raw, 21, 17) == 0b11000 && bits(raw, 11, 10) == 0b10) {
                const u32 opcode = bits(raw, 16, 12);
                const u32 sz_lo = bit(raw, 22);
                switch (opcode) {
                    case 0x03: d.op = U ? Opcode::SIMD_UADDLV : Opcode::SIMD_SADDLV; d.mnemonic = U ? "SIMD.UADDLV" : "SIMD.SADDLV"; return d;
                    case 0x0A: d.op = U ? Opcode::SIMD_UMAXV : Opcode::SIMD_SMAXV; d.mnemonic = U ? "SIMD.UMAXV" : "SIMD.SMAXV"; return d;
                    case 0x0C: d.elem_size = sz_lo ? 3 : 2; d.op = Opcode::SIMD_FMAXNMV; d.mnemonic = "SIMD.FMAXNMV"; return d;
                    case 0x0F: d.elem_size = sz_lo ? 3 : 2; d.op = Opcode::SIMD_FMAXV; d.mnemonic = "SIMD.FMAXV"; return d;
                    case 0x1A: d.op = U ? Opcode::SIMD_UMINV : Opcode::SIMD_SMINV; d.mnemonic = U ? "SIMD.UMINV" : "SIMD.SMINV"; return d;
                    case 0x1B: d.op = Opcode::SIMD_ADDV; d.mnemonic = "SIMD.ADDV"; return d;
                    case 0x1C: d.elem_size = sz_lo ? 3 : 2; d.op = Opcode::SIMD_FMINNMV; d.mnemonic = "SIMD.FMINNMV"; return d;
                    case 0x1F: d.elem_size = sz_lo ? 3 : 2; d.op = Opcode::SIMD_FMINV; d.mnemonic = "SIMD.FMINV"; return d;
                    default: break;
                }
            }
        } else {
            // Advanced SIMD Scalar
            if (bit(raw, 31) == 0) {
                if (bits(raw, 24, 21) == 0b0000 && bit(raw, 15) == 0 && bit(raw, 10) == 1) {
                    const u32 imm5 = bits(raw, 20, 16);
                    const u32 tz = imm5 ? static_cast<u32>(std::countr_zero(imm5)) : 0u;
                    d.elem_size = static_cast<u8>(tz);
                    d.elem_index = static_cast<u8>(imm5 >> (tz + 1));
                    d.op = Opcode::SIMD_SCALAR_DUP;
                    d.mnemonic = "SIMD.SCALAR.DUP";
                    return d;
                }
                if (bit(raw, 24) == 0 && bits(raw, 21, 17) == 0b11000 && bits(raw, 11, 10) == 0b10) {
                    const u32 opcode = bits(raw, 16, 12);
                    const u32 sz_lo = bit(raw, 22);
                    if (U == 1 && opcode == 0x0D) {
                        d.elem_size = sz_lo ? 3 : 2;
                        d.op = Opcode::SIMD_SCALAR_FADDP;
                        d.mnemonic = "SIMD.SCALAR.FADDP";
                        return d;
                    }
                    d.op = Opcode::SIMD_SCALAR_PAIRWISE;
                    d.mnemonic = "SIMD.SCALAR.PAIRWISE";
                    return d;
                }
                if (bit(raw, 24) == 0 && bits(raw, 21, 17) == 0b10000 && bits(raw, 11, 10) == 0b10) {
                    const u32 opcode = bits(raw, 16, 12);
                    const u32 sz_lo = bit(raw, 22);
                    if (opcode == 0x1D && bit(raw, 23) == 0) {
                        d.elem_size = sz_lo ? 3 : 2;
                        d.op = U ? Opcode::SIMD_SCALAR_UCVTF : Opcode::SIMD_SCALAR_SCVTF;
                        d.mnemonic = U ? "SIMD.SCALAR.UCVTF" : "SIMD.SCALAR.SCVTF";
                        return d;
                    }
                    d.op = Opcode::SIMD_SCALAR_TWOREG_MISC;
                    d.mnemonic = "SIMD.SCALAR.TWOREG_MISC";
                    return d;
                }
                if (bit(raw, 24) == 0 && bit(raw, 21) == 1 && bit(raw, 10) == 1) {
                    d.op = Opcode::SIMD_SCALAR_THREE_SAME;
                    d.mnemonic = "SIMD.SCALAR.THREE_SAME";
                    return d;
                }
                if (bit(raw, 24) == 0 && bit(raw, 21) == 1 && bits(raw, 11, 10) == 0b00) {
                    d.op = Opcode::SIMD_SCALAR_THREE_DIFF;
                    d.mnemonic = "SIMD.SCALAR.THREE_DIFF";
                    return d;
                }
                if (bit(raw, 24) == 1 && bit(raw, 10) == 1) {
                    d.op = Opcode::SIMD_SCALAR_SHIFT_IMM;
                    d.mnemonic = "SIMD.SCALAR.SHIFT_IMM";
                    return d;
                }
                if (bit(raw, 24) == 1 && bit(raw, 10) == 0) {
                    const u32 sz_lo = bit(raw, 22);
                    const u32 L = bit(raw, 21);
                    const u32 H = bit(raw, 11);
                    const u32 opcode = bits(raw, 15, 12);
                    d.elem_size = sz_lo ? 3 : 2;
                    d.elem_index = sz_lo ? static_cast<u8>(H) : static_cast<u8>((H << 1) | L);
                    if (opcode == 0x9 && U == 0) {
                        d.op = Opcode::SIMD_SCALAR_FMUL_ELEM;
                        d.mnemonic = "SIMD.SCALAR.FMUL (elem)";
                        return d;
                    }
                    d.op = Opcode::SIMD_SCALAR_ELEM;
                    d.mnemonic = "SIMD.SCALAR.ELEM";
                    return d;
                }
            }
        }
    }

    d.group = InsnGroup::Unknown;
    d.op = Opcode::Invalid;
    d.mnemonic = "UNKNOWN_FP_SIMD";
    return d;
}

}  // namespace

// =============================================================================
// Architectural Immediate Decoders (ARMv8.0-A)
// =============================================================================

bool decode_bitmask(u32 N, u32 imms, u32 immr, bool immediate, u32 reg_size, u64& wmask, u64& tmask) {
    const u32 combined = ((N & 1u) << 6) | (~imms & 0x3Fu);
    if (combined == 0) {
        return false;
    }
    const u32 len = 31u - static_cast<u32>(std::countl_zero(combined));
    if (len < 1u) {
        return false;
    }
    const u32 esize = 1u << len;
    if (esize > reg_size) {
        return false;
    }
    const u32 levels = esize - 1u;
    if (immediate && (imms & levels) == levels) {
        return false;
    }

    const u32 S = imms & levels;
    const u32 R = immr & levels;
    const u32 diff = (S - R) & 0x3Fu;
    const u32 d = diff & levels;

    const u64 welem = (S + 1u == 64u) ? ~0ULL : ((1ULL << (S + 1u)) - 1ULL);
    const u64 telem = (d + 1u == 64u) ? ~0ULL : ((1ULL << (d + 1u)) - 1ULL);

    wmask = replicate(ror_bits(welem, R, esize), esize, reg_size);
    tmask = replicate(telem, esize, reg_size);
    return true;
}

u32 vfp_expand_imm32(u8 imm8) {
    const u32 a = (imm8 >> 7) & 1u;
    const u32 b = (imm8 >> 6) & 1u;
    const u32 cdefgh = imm8 & 0x3Fu;
    const u32 exp = ((b ^ 1u) << 7) | (b ? 0x7Cu : 0x00u) | ((cdefgh >> 4) & 0x3u);
    const u32 frac = (cdefgh & 0xFu) << 19;
    return (a << 31) | (exp << 23) | frac;
}

u64 vfp_expand_imm64(u8 imm8) {
    const u64 a = (imm8 >> 7) & 1u;
    const u64 b = (imm8 >> 6) & 1u;
    const u64 cdefgh = imm8 & 0x3Fu;
    const u64 exp = ((b ^ 1ULL) << 10) | (b ? 0x3FCULL : 0x000ULL) | ((cdefgh >> 4) & 0x3ULL);
    const u64 frac = (cdefgh & 0xFULL) << 48;
    return (a << 63) | (exp << 52) | frac;
}

u64 adv_simd_expand_imm(u32 op, u32 cmode, u8 abcdefgh) {
    const u64 x = abcdefgh;
    switch (cmode >> 1) {
        case 0b000: return replicate(x, 32, 64);
        case 0b001: return replicate(x << 8, 32, 64);
        case 0b010: return replicate(x << 16, 32, 64);
        case 0b011: return replicate(x << 24, 32, 64);
        case 0b100: return replicate(x, 16, 64);
        case 0b101: return replicate(x << 8, 16, 64);
        case 0b110: {
            const u64 lane = (cmode & 1u) ? ((x << 16) | 0xFFFFULL) : ((x << 8) | 0xFFULL);
            return replicate(lane, 32, 64);
        }
        case 0b111: {
            if ((cmode & 1u) == 0) {
                if (op == 0) {
                    return replicate(x, 8, 64);
                }
                u64 res = 0;
                for (u32 i = 0; i < 8; ++i) {
                    if ((x >> i) & 1u) {
                        res |= (0xFFULL << (i * 8));
                    }
                }
                return res;
            }
            return (op == 0) ? replicate(vfp_expand_imm32(abcdefgh), 32, 64)
                             : vfp_expand_imm64(abcdefgh);
        }
    }
    return 0;
}

const char* group_name(InsnGroup g) {
    switch (g) {
        case InsnGroup::DataProcImm:  return "DataProcImm";
        case InsnGroup::BranchSystem: return "BranchSystem";
        case InsnGroup::LoadStore:    return "LoadStore";
        case InsnGroup::DataProcReg:  return "DataProcReg";
        case InsnGroup::ScalarFp:     return "ScalarFp";
        case InsnGroup::SimdNeon:     return "SimdNeon";
        case InsnGroup::Crypto:       return "Crypto";
        case InsnGroup::LseAtomic:    return "LseAtomic";
        case InsnGroup::Unknown:      return "Unknown";
    }
    return "Unknown";
}

const char* cond_name(Cond c) {
    static constexpr const char* kNames[16] = {
        "EQ", "NE", "CS", "CC", "MI", "PL", "VS", "VC",
        "HI", "LS", "GE", "LT", "GT", "LE", "AL", "NV"
    };
    return kNames[static_cast<u8>(c) & 15u];
}

const char* shift_name(ShiftType s) {
    static constexpr const char* kNames[4] = {"LSL", "LSR", "ASR", "ROR"};
    return kNames[static_cast<u8>(s) & 3u];
}

const char* extend_name(ExtendType e) {
    static constexpr const char* kNames[8] = {
        "UXTB", "UXTH", "UXTW", "UXTX", "SXTB", "SXTH", "SXTW", "SXTX"
    };
    if (e == ExtendType::None) return "";
    return kNames[static_cast<u8>(e) & 7u];
}

DecodedInsn decode_insn(u32 raw, u64 pc) {
    if (raw == 0xE7FFDEFEu || (raw & 0xFFFF0000u) == 0x00000000u) {
        DecodedInsn d{};
        d.raw = raw;
        d.pc = pc;
        d.group = InsnGroup::BranchSystem;
        d.op = Opcode::UDF;
        d.mnemonic = "UDF";
        d.uimm = raw & 0xFFFFu;
        return d;
    }
    const u32 op0 = bits(raw, 28, 25);
    if ((op0 & 0b1110u) == 0b1000u) return decode_dp_imm(raw, pc);
    if ((op0 & 0b1110u) == 0b1010u) return decode_branch_sys(raw, pc);
    if ((op0 & 0b0101u) == 0b0100u) return decode_load_store(raw, pc);
    if ((op0 & 0b0111u) == 0b0101u) return decode_dp_reg(raw, pc);
    if ((op0 & 0b0111u) == 0b0111u) return decode_fp_simd(raw, pc);

    DecodedInsn d{};
    d.raw = raw;
    d.pc = pc;
    d.group = InsnGroup::Unknown;
    d.op = Opcode::Invalid;
    d.mnemonic = "UNKNOWN_TOP";
    return d;
}

std::string sysreg_name(u32 enc) {
    const u32 op0 = (enc >> 14) & 3u;
    const u32 op1 = (enc >> 11) & 7u;
    const u32 crn = (enc >> 7) & 15u;
    const u32 crm = (enc >> 3) & 15u;
    const u32 op2 = enc & 7u;

    if (op0 == 3 && op1 == 3 && crn == 13 && crm == 0 && op2 == 2) return "TPIDR_EL0";
    if (op0 == 3 && op1 == 3 && crn == 13 && crm == 0 && op2 == 3) return "TPIDRRO_EL0";
    if (op0 == 3 && op1 == 3 && crn == 14 && crm == 0 && op2 == 0) return "CNTFRQ_EL0";
    if (op0 == 3 && op1 == 3 && crn == 14 && crm == 0 && op2 == 2) return "CNTVCT_EL0";
    if (op0 == 3 && op1 == 3 && crn == 4 && crm == 4 && op2 == 0)  return "FPCR";
    if (op0 == 3 && op1 == 3 && crn == 4 && crm == 4 && op2 == 1)  return "FPSR";
    if (op0 == 3 && op1 == 3 && crn == 4 && crm == 2 && op2 == 0)  return "NZCV";
    if (op0 == 3 && op1 == 3 && crn == 0 && crm == 0 && op2 == 1)  return "CTR_EL0";
    if (op0 == 3 && op1 == 3 && crn == 0 && crm == 0 && op2 == 7)  return "DCZID_EL0";

    char buf[64];
    std::snprintf(buf, sizeof(buf), "S%u_%u_C%u_C%u_%u", op0, op1, crn, crm, op2);
    return buf;
}

}  // namespace b2::a64
