#include "aarch64/insn.hpp"

#include <cstdio>
#include <sstream>

namespace b2::a64 {

namespace {

std::string gpr(u8 r, bool sf, bool sp_allowed) {
    if (r == 31) {
        if (sp_allowed) return sf ? "sp" : "wsp";
        return sf ? "xzr" : "wzr";
    }
    return (sf ? "x" : "w") + std::to_string(r);
}

std::string fpr(u8 r, u8 bytes) {
    const char* pfx = "v";
    if (bytes == 1) pfx = "b";
    else if (bytes == 2) pfx = "h";
    else if (bytes == 4) pfx = "s";
    else if (bytes == 8) pfx = "d";
    else if (bytes == 16) pfx = "q";
    return std::string(pfx) + std::to_string(r);
}

std::string hex_u64(u64 v) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "0x%llx", static_cast<unsigned long long>(v));
    return buf;
}

std::string hex_i64(i64 v) {
    char buf[32];
    if (v < 0) {
        std::snprintf(buf, sizeof(buf), "-0x%llx", static_cast<unsigned long long>(-v));
    } else {
        std::snprintf(buf, sizeof(buf), "0x%llx", static_cast<unsigned long long>(v));
    }
    return buf;
}

}  // namespace

std::string format_insn(const DecodedInsn& d) {
    std::ostringstream os;
    switch (d.op) {
        case Opcode::ADR:
        case Opcode::ADRP:
            os << d.mnemonic << " " << gpr(d.rd, true, false) << ", " << hex_u64(d.uimm);
            return os.str();
        case Opcode::ADD_IMM:
        case Opcode::ADDS_IMM:
        case Opcode::SUB_IMM:
        case Opcode::SUBS_IMM:
            os << d.mnemonic << " " << gpr(d.rd, d.sf, !d.set_flags) << ", "
               << gpr(d.rn, d.sf, true) << ", #" << hex_u64(d.uimm);
            return os.str();
        case Opcode::AND_IMM:
        case Opcode::ORR_IMM:
        case Opcode::EOR_IMM:
        case Opcode::ANDS_IMM:
            os << d.mnemonic << " " << gpr(d.rd, d.sf, !d.set_flags) << ", "
               << gpr(d.rn, d.sf, false) << ", #" << hex_u64(d.uimm);
            return os.str();
        case Opcode::MOVZ:
        case Opcode::MOVN:
        case Opcode::MOVK:
            os << d.mnemonic << " " << gpr(d.rd, d.sf, false) << ", #" << hex_u64(d.uimm);
            if (d.hw != 0) os << ", lsl #" << static_cast<int>(d.hw);
            return os.str();
        case Opcode::B:
        case Opcode::BL:
            os << d.mnemonic << " " << hex_u64(d.branch_target);
            return os.str();
        case Opcode::B_COND:
            os << "B." << cond_name(d.cond) << " " << hex_u64(d.branch_target);
            return os.str();
        case Opcode::CBZ:
        case Opcode::CBNZ:
            os << d.mnemonic << " " << gpr(d.rd, d.sf, false) << ", " << hex_u64(d.branch_target);
            return os.str();
        case Opcode::TBZ:
        case Opcode::TBNZ:
            os << d.mnemonic << " " << gpr(d.rd, d.sf, false) << ", #" << static_cast<int>(d.bit_pos)
               << ", " << hex_u64(d.branch_target);
            return os.str();
        case Opcode::BR:
        case Opcode::BLR:
        case Opcode::RET:
            os << d.mnemonic << " " << gpr(d.rn, true, false);
            return os.str();
        case Opcode::LDRB:
        case Opcode::LDRH:
        case Opcode::LDR:
        case Opcode::LDRSB:
        case Opcode::LDRSH:
        case Opcode::LDRSW:
        case Opcode::STRB:
        case Opcode::STRH:
        case Opcode::STR:
        case Opcode::LDR_SIMD:
        case Opcode::STR_SIMD: {
            os << d.mnemonic << " " << (d.is_vec ? fpr(d.rd, d.access_bytes) : gpr(d.rd, d.sf, false)) << ", ";
            if (d.addr_mode == AddrMode::RegOffset) {
                const bool rm64 = (d.extend_type == ExtendType::UXTX || d.extend_type == ExtendType::SXTX);
                os << "[" << gpr(d.rn, true, true) << ", " << gpr(d.rm, rm64, false);
                if (d.extend_type != ExtendType::None) {
                    os << ", " << extend_name(d.extend_type);
                    if (d.shift_amt) os << " #" << static_cast<int>(d.shift_amt);
                }
                os << "]";
            } else if (d.addr_mode == AddrMode::PreIndex) {
                os << "[" << gpr(d.rn, true, true) << ", #" << hex_i64(d.imm) << "]!";
            } else if (d.addr_mode == AddrMode::PostIndex) {
                os << "[" << gpr(d.rn, true, true) << "], #" << hex_i64(d.imm);
            } else {
                os << "[" << gpr(d.rn, true, true);
                if (d.imm != 0) os << ", #" << hex_i64(d.imm);
                os << "]";
            }
            return os.str();
        }
        case Opcode::LDP:
        case Opcode::STP:
        case Opcode::LDPSW:
        case Opcode::LDNP:
        case Opcode::STNP:
        case Opcode::LDP_SIMD:
        case Opcode::STP_SIMD:
        case Opcode::LDNP_SIMD:
        case Opcode::STNP_SIMD: {
            os << d.mnemonic << " "
               << (d.is_vec ? fpr(d.rd, d.access_bytes) : gpr(d.rd, d.sf, false)) << ", "
               << (d.is_vec ? fpr(d.ra, d.access_bytes) : gpr(d.ra, d.sf, false)) << ", ";
            if (d.addr_mode == AddrMode::PreIndex) {
                os << "[" << gpr(d.rn, true, true) << ", #" << hex_i64(d.imm) << "]!";
            } else if (d.addr_mode == AddrMode::PostIndex) {
                os << "[" << gpr(d.rn, true, true) << "], #" << hex_i64(d.imm);
            } else {
                os << "[" << gpr(d.rn, true, true);
                if (d.imm != 0) os << ", #" << hex_i64(d.imm);
                os << "]";
            }
            return os.str();
        }
        case Opcode::ADD_SHIFT:
        case Opcode::ADDS_SHIFT:
        case Opcode::SUB_SHIFT:
        case Opcode::SUBS_SHIFT:
        case Opcode::AND_REG:
        case Opcode::ORR_REG:
        case Opcode::EOR_REG:
            os << d.mnemonic << " " << gpr(d.rd, d.sf, false) << ", "
               << gpr(d.rn, d.sf, false) << ", " << gpr(d.rm, d.sf, false);
            if (d.shift_amt != 0) {
                os << ", " << shift_name(d.shift_type) << " #" << static_cast<int>(d.shift_amt);
            }
            return os.str();
        case Opcode::ADD_EXT:
        case Opcode::ADDS_EXT:
        case Opcode::SUB_EXT:
        case Opcode::SUBS_EXT:
            os << d.mnemonic << " " << gpr(d.rd, d.sf, !d.set_flags) << ", "
               << gpr(d.rn, d.sf, true) << ", " << gpr(d.rm, false, false)
               << ", " << extend_name(d.extend_type);
            if (d.shift_amt != 0) os << " #" << static_cast<int>(d.shift_amt);
            return os.str();
        default:
            os << d.mnemonic << " (raw=" << hex_u64(d.raw) << ")";
            return os.str();
    }
}

}  // namespace b2::a64
