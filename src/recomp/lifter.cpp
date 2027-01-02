#include "recomp/lifter.hpp"

#include "aarch64/decode.hpp"
#include "recomp/game_patches.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <iomanip>
#include <set>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace b2::recomp {

namespace {

using a64::AddrMode;
using a64::DecodedInsn;
using a64::ExtendType;
using a64::Opcode;

std::string hex_u64(u64 v) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "0x%llxULL", static_cast<unsigned long long>(v));
    return buf;
}

std::string hex_u32(u32 v) {
    char buf[24];
    std::snprintf(buf, sizeof(buf), "0x%xu", v);
    return buf;
}

std::string sub_ident(u64 va) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "sub_%llx", static_cast<unsigned long long>(va));
    return buf;
}

std::string label_ident(u64 va) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "L_%llx", static_cast<unsigned long long>(va));
    return buf;
}

// Read GPR as 64-bit (`sp_allowed` selects SP vs 0 for reg 31).
std::string rx64(u8 reg, bool sp_allowed = false) {
    if (reg == 31) return sp_allowed ? "ctx.x[31]" : "0ULL";
    return "ctx.x[" + std::to_string(reg) + "]";
}

// Read GPR as 32-bit (`sp_allowed` selects WSP vs 0 for reg 31).
std::string rx32(u8 reg, bool sp_allowed = false) {
    if (reg == 31) return sp_allowed ? "u32(ctx.x[31])" : "0u";
    return "u32(ctx.x[" + std::to_string(reg) + "])";
}

// Emit GPR assignment (32-bit writes auto zero-extend into u64!).
void emit_write_gpr(std::ostream& os, u8 rd, bool sf, bool sp_allowed, const std::string& expr) {
    if (rd == 31 && !sp_allowed) {
        os << "    (void)(" << expr << ");\n";
        return;
    }
    if (sf) {
        os << "    ctx.x[" << static_cast<int>(rd) << "] = " << expr << ";\n";
    } else {
        os << "    ctx.x[" << static_cast<int>(rd) << "] = u64(u32(" << expr << "));\n";
    }
}

std::string cond_expr(a64::Cond c) {
    return "cond_eval(" + std::to_string(static_cast<unsigned>(c)) + "u, fn, fz, fc, fv)";
}

std::string emit_ea_expr(const DecodedInsn& d) {
    const std::string base = rx64(d.rn, true);
    if (d.addr_mode == AddrMode::RegOffset) {
        const std::string idx = rx64(d.rm, false);
        const u8 ext = static_cast<u8>(d.extend_type);
        if (ext == 3 && d.shift_amt == 0) {
            return "(" + base + " + " + idx + ")";
        }
        return "(" + base + " + extend_val(" + idx + ", " + std::to_string(ext) + "u, " +
               std::to_string(d.shift_amt) + "u))";
    }
    if (d.addr_mode == AddrMode::Offset || d.addr_mode == AddrMode::PreIndex) {
        if (d.imm == 0) return base;
        if (d.imm > 0) return "(" + base + " + " + hex_u64(static_cast<u64>(d.imm)) + ")";
        return "(" + base + " - " + hex_u64(static_cast<u64>(-d.imm)) + ")";
    }
    // PostIndex accesses at current base before updating rn
    return base;
}

void emit_branch_action(std::ostream& os,
                        const analysis::ProgramAnalysis& prog,
                        const analysis::Function& fn,
                        u64 target) {
    if (target >= fn.start && target < fn.end) {
        os << "goto " << label_ident(target) << ";";
        return;
    }
    auto pit = prog.plt_by_va.find(target);
    if (pit != prog.plt_by_va.end()) {
        os << "{ hle_" << sanitize_ident(prog.plt_stubs[pit->second].symbol_name) << "(ctx); return; }";
        return;
    }
    if (prog.func_by_start.count(target)) {
        os << "{ " << sub_ident(target) << "(ctx); return; }";
        return;
    }
    os << "{ dispatch_indirect(ctx, kMainImageBase + " << hex_u64(target) << "); return; }";
}

void emit_insn(const DecodedInsn& d,
               const analysis::ProgramAnalysis& prog,
               const analysis::Function& fn,
               const std::unordered_map<u64, const analysis::JumpTable*>& jt_map,
               std::ostream& os,
               RecompStats& stats) {
    switch (d.op) {
        // =====================================================================
        // Data Processing — Immediate
        // =====================================================================
        case Opcode::ADR:
        case Opcode::ADRP:
            emit_write_gpr(os, d.rd, true, false, "kMainImageBase + " + hex_u64(d.uimm));
            break;

        case Opcode::ADD_IMM:
            if (d.sf) emit_write_gpr(os, d.rd, true, true, rx64(d.rn, true) + " + " + hex_u64(d.uimm));
            else      emit_write_gpr(os, d.rd, false, true, rx32(d.rn, true) + " + " + hex_u32(static_cast<u32>(d.uimm)));
            break;

        case Opcode::SUB_IMM:
            if (d.sf) emit_write_gpr(os, d.rd, true, true, rx64(d.rn, true) + " - " + hex_u64(d.uimm));
            else      emit_write_gpr(os, d.rd, false, true, rx32(d.rn, true) + " - " + hex_u32(static_cast<u32>(d.uimm)));
            break;

        case Opcode::ADDS_IMM:
            if (d.sf) emit_write_gpr(os, d.rd, true, false, "adds64(" + rx64(d.rn, true) + ", " + hex_u64(d.uimm) + ", fn, fz, fc, fv)");
            else      emit_write_gpr(os, d.rd, false, false, "adds32(" + rx32(d.rn, true) + ", " + hex_u32(static_cast<u32>(d.uimm)) + ", fn, fz, fc, fv)");
            break;

        case Opcode::SUBS_IMM:
            if (d.sf) emit_write_gpr(os, d.rd, true, false, "subs64(" + rx64(d.rn, true) + ", " + hex_u64(d.uimm) + ", fn, fz, fc, fv)");
            else      emit_write_gpr(os, d.rd, false, false, "subs32(" + rx32(d.rn, true) + ", " + hex_u32(static_cast<u32>(d.uimm)) + ", fn, fz, fc, fv)");
            break;

        case Opcode::AND_IMM:
            if (d.sf) emit_write_gpr(os, d.rd, true, true, rx64(d.rn) + " & " + hex_u64(d.uimm));
            else      emit_write_gpr(os, d.rd, false, true, rx32(d.rn) + " & " + hex_u32(static_cast<u32>(d.uimm)));
            break;

        case Opcode::ORR_IMM:
            if (d.sf) emit_write_gpr(os, d.rd, true, true, rx64(d.rn) + " | " + hex_u64(d.uimm));
            else      emit_write_gpr(os, d.rd, false, true, rx32(d.rn) + " | " + hex_u32(static_cast<u32>(d.uimm)));
            break;

        case Opcode::EOR_IMM:
            if (d.sf) emit_write_gpr(os, d.rd, true, true, rx64(d.rn) + " ^ " + hex_u64(d.uimm));
            else      emit_write_gpr(os, d.rd, false, true, rx32(d.rn) + " ^ " + hex_u32(static_cast<u32>(d.uimm)));
            break;

        case Opcode::ANDS_IMM:
            if (d.sf) emit_write_gpr(os, d.rd, true, false, "set_nz64(" + rx64(d.rn) + " & " + hex_u64(d.uimm) + ", fn, fz, fc, fv)");
            else      emit_write_gpr(os, d.rd, false, false, "set_nz32(" + rx32(d.rn) + " & " + hex_u32(static_cast<u32>(d.uimm)) + ", fn, fz, fc, fv)");
            break;

        case Opcode::MOVZ:
            emit_write_gpr(os, d.rd, d.sf, false, hex_u64(d.uimm << d.hw));
            break;

        case Opcode::MOVN:
            if (d.sf) emit_write_gpr(os, d.rd, true, false, hex_u64(~(d.uimm << d.hw)));
            else      emit_write_gpr(os, d.rd, false, false, hex_u32(~static_cast<u32>(d.uimm << d.hw)));
            break;

        case Opcode::MOVK: {
            const u64 mask = ~(0xFFFFULL << d.hw);
            const u64 ins = d.uimm << d.hw;
            if (d.sf) emit_write_gpr(os, d.rd, true, false, "(" + rx64(d.rd) + " & " + hex_u64(mask) + ") | " + hex_u64(ins));
            else      emit_write_gpr(os, d.rd, false, false, "(" + rx32(d.rd) + " & " + hex_u32(static_cast<u32>(mask)) + ") | " + hex_u32(static_cast<u32>(ins)));
            break;
        }

        case Opcode::UBFM:
            if (d.sf) emit_write_gpr(os, d.rd, true, false, "ubfm64(" + rx64(d.rn) + ", " + std::to_string(d.immr) + "u, " + hex_u64(d.uimm) + ", " + hex_u64(static_cast<u64>(d.imm)) + ")");
            else      emit_write_gpr(os, d.rd, false, false, "ubfm32(" + rx32(d.rn) + ", " + std::to_string(d.immr) + "u, " + hex_u32(static_cast<u32>(d.uimm)) + ", " + hex_u32(static_cast<u32>(d.imm)) + ")");
            break;

        case Opcode::SBFM:
            if (d.sf) emit_write_gpr(os, d.rd, true, false, "sbfm64(" + rx64(d.rn) + ", " + std::to_string(d.immr) + "u, " + std::to_string(d.imms) + "u, " + hex_u64(d.uimm) + ", " + hex_u64(static_cast<u64>(d.imm)) + ")");
            else      emit_write_gpr(os, d.rd, false, false, "sbfm32(" + rx32(d.rn) + ", " + std::to_string(d.immr) + "u, " + std::to_string(d.imms) + "u, " + hex_u32(static_cast<u32>(d.uimm)) + ", " + hex_u32(static_cast<u32>(d.imm)) + ")");
            break;

        case Opcode::BFM:
            if (d.sf) emit_write_gpr(os, d.rd, true, false, "bfm64(" + rx64(d.rd) + ", " + rx64(d.rn) + ", " + std::to_string(d.immr) + "u, " + hex_u64(d.uimm) + ", " + hex_u64(static_cast<u64>(d.imm)) + ")");
            else      emit_write_gpr(os, d.rd, false, false, "bfm32(" + rx32(d.rd) + ", " + rx32(d.rn) + ", " + std::to_string(d.immr) + "u, " + hex_u32(static_cast<u32>(d.uimm)) + ", " + hex_u32(static_cast<u32>(d.imm)) + ")");
            break;

        case Opcode::EXTR:
            if (d.sf) emit_write_gpr(os, d.rd, true, false, "extr64(" + rx64(d.rn) + ", " + rx64(d.rm) + ", " + std::to_string(d.shift_amt) + "u)");
            else      emit_write_gpr(os, d.rd, false, false, "extr32(" + rx32(d.rn) + ", " + rx32(d.rm) + ", " + std::to_string(d.shift_amt) + "u)");
            break;

        // =====================================================================
        // Branches, Barriers & System
        // =====================================================================
        case Opcode::B:
            os << "    ";
            emit_branch_action(os, prog, fn, d.branch_target);
            os << "\n";
            break;

        case Opcode::B_COND:
            os << "    if (" << cond_expr(d.cond) << ") ";
            emit_branch_action(os, prog, fn, d.branch_target);
            os << "\n";
            break;

        case Opcode::CBZ:
            os << "    if ((" << (d.sf ? rx64(d.rd) : rx32(d.rd)) << ") == 0) ";
            emit_branch_action(os, prog, fn, d.branch_target);
            os << "\n";
            break;

        case Opcode::CBNZ:
            os << "    if ((" << (d.sf ? rx64(d.rd) : rx32(d.rd)) << ") != 0) ";
            emit_branch_action(os, prog, fn, d.branch_target);
            os << "\n";
            break;

        case Opcode::TBZ:
            os << "    if (((" << rx64(d.rd) << " >> " << static_cast<int>(d.bit_pos) << ") & 1ULL) == 0) ";
            emit_branch_action(os, prog, fn, d.branch_target);
            os << "\n";
            break;

        case Opcode::TBNZ:
            os << "    if (((" << rx64(d.rd) << " >> " << static_cast<int>(d.bit_pos) << ") & 1ULL) != 0) ";
            emit_branch_action(os, prog, fn, d.branch_target);
            os << "\n";
            break;

        case Opcode::BL: {
            auto pit = prog.plt_by_va.find(d.branch_target);
            if (pit != prog.plt_by_va.end()) {
                os << "    hle_" << sanitize_ident(prog.plt_stubs[pit->second].symbol_name) << "(ctx);\n";
            } else if (prog.func_by_start.count(d.branch_target)) {
                os << "    " << sub_ident(d.branch_target) << "(ctx);\n";
            } else {
                os << "    dispatch_indirect(ctx, kMainImageBase + " << hex_u64(d.branch_target) << ");\n";
            }
            break;
        }

        case Opcode::BLR:
            os << "    dispatch_indirect(ctx, " << rx64(d.rn) << ");\n";
            break;

        case Opcode::BR: {
            auto jtit = jt_map.find(d.pc);
            if (jtit != jt_map.end()) {
                const auto* jt = jtit->second;
                std::set<u64> uniq_targets(jt->targets.begin(), jt->targets.end());
                os << "    switch (" << rx64(d.rn) << " - kMainImageBase) {\n";
                for (u64 tgt : uniq_targets) {
                    os << "      case " << hex_u64(tgt) << ": goto " << label_ident(tgt) << ";\n";
                }
                os << "      default: dispatch_indirect(ctx, " << rx64(d.rn) << "); return;\n";
                os << "    }\n";
            } else {
                os << "    dispatch_indirect(ctx, " << rx64(d.rn) << "); return;\n";
            }
            break;
        }

        case Opcode::RET:
            os << "    return;\n";
            break;

        case Opcode::NOP:
        case Opcode::YIELD:
        case Opcode::WFE:
        case Opcode::WFI:
        case Opcode::SEV:
        case Opcode::SEVL:
        case Opcode::HINT:
        case Opcode::PRFM:
        case Opcode::PRFM_LIT:
            break;

        case Opcode::CLREX:
            os << "    ctx.excl_size = 0;\n";
            break;

        case Opcode::DMB:
        case Opcode::DSB:
        case Opcode::ISB:
            os << "    std::atomic_thread_fence(std::memory_order_seq_cst);\n";
            break;

        case Opcode::UDF:
        case Opcode::BRK:
        case Opcode::HLT:
            os << "    trap_udf(" << hex_u64(d.pc) << ", " << static_cast<unsigned>(d.uimm) << "u);\n";
            break;

        // =====================================================================
        // Loads & Stores (GPR & Scalar SIMD/FP & Pairs & Exclusives)
        // =====================================================================
        case Opcode::LDRB:
        case Opcode::LDRH:
        case Opcode::LDR:
        case Opcode::LDRSB:
        case Opcode::LDRSH:
        case Opcode::LDRSW: {
            const std::string ea = emit_ea_expr(d);
            os << "    { const u64 ea = " << ea << "; ";
            std::string val_expr;
            if (d.op == Opcode::LDRB) val_expr = "u64(mem_read<u8>(mem, ea))";
            else if (d.op == Opcode::LDRH) val_expr = "u64(mem_read<u16>(mem, ea))";
            else if (d.op == Opcode::LDR && !d.sf) val_expr = "u64(mem_read<u32>(mem, ea))";
            else if (d.op == Opcode::LDR && d.sf) val_expr = "mem_read<u64>(mem, ea)";
            else if (d.op == Opcode::LDRSB && !d.sf) val_expr = "u64(u32(i32(mem_read<i8>(mem, ea))))";
            else if (d.op == Opcode::LDRSB && d.sf) val_expr = "u64(i64(mem_read<i8>(mem, ea)))";
            else if (d.op == Opcode::LDRSH && !d.sf) val_expr = "u64(u32(i32(mem_read<i16>(mem, ea))))";
            else if (d.op == Opcode::LDRSH && d.sf) val_expr = "u64(i64(mem_read<i16>(mem, ea)))";
            else val_expr = "u64(i64(mem_read<i32>(mem, ea)))";  // LDRSW
            os << "const u64 lv = " << val_expr << "; ";
            if (d.addr_mode == AddrMode::PreIndex || d.addr_mode == AddrMode::PostIndex) {
                if (d.imm > 0) os << "ctx.x[" << static_cast<int>(d.rn) << "] += " << hex_u64(static_cast<u64>(d.imm)) << "; ";
                else if (d.imm < 0) os << "ctx.x[" << static_cast<int>(d.rn) << "] -= " << hex_u64(static_cast<u64>(-d.imm)) << "; ";
            }
            if (d.rd != 31) os << "ctx.x[" << static_cast<int>(d.rd) << "] = lv;";
            else os << "(void)lv;";
            os << " }\n";
            break;
        }

        case Opcode::STRB:
        case Opcode::STRH:
        case Opcode::STR: {
            const std::string ea = emit_ea_expr(d);
            os << "    { const u64 ea = " << ea << "; ";
            if (d.op == Opcode::STRB) os << "mem_write<u8>(mem, ea, u8(" << rx32(d.rd) << ")); ";
            else if (d.op == Opcode::STRH) os << "mem_write<u16>(mem, ea, u16(" << rx32(d.rd) << ")); ";
            else if (!d.sf) os << "mem_write<u32>(mem, ea, " << rx32(d.rd) << "); ";
            else os << "mem_write<u64>(mem, ea, " << rx64(d.rd) << "); ";
            if (d.addr_mode == AddrMode::PreIndex || d.addr_mode == AddrMode::PostIndex) {
                if (d.imm > 0) os << "ctx.x[" << static_cast<int>(d.rn) << "] += " << hex_u64(static_cast<u64>(d.imm)) << ";";
                else if (d.imm < 0) os << "ctx.x[" << static_cast<int>(d.rn) << "] -= " << hex_u64(static_cast<u64>(-d.imm)) << ";";
            }
            os << " }\n";
            break;
        }

        case Opcode::LDR_SIMD: {
            const std::string ea = emit_ea_expr(d);
            os << "    { const u64 ea = " << ea << "; ";
            if (d.access_bytes == 1) os << "ctx.v[" << static_cast<int>(d.rd) << "].set_scalar_zero<u8>(mem_read<u8>(mem, ea)); ";
            else if (d.access_bytes == 2) os << "ctx.v[" << static_cast<int>(d.rd) << "].set_scalar_zero<u16>(mem_read<u16>(mem, ea)); ";
            else if (d.access_bytes == 4) os << "ctx.v[" << static_cast<int>(d.rd) << "].set_scalar_zero<u32>(mem_read<u32>(mem, ea)); ";
            else if (d.access_bytes == 8) os << "ctx.v[" << static_cast<int>(d.rd) << "].set_scalar_zero<u64>(mem_read<u64>(mem, ea)); ";
            else os << "ctx.v[" << static_cast<int>(d.rd) << "] = mem_read<Vec128>(mem, ea); ";
            if (d.addr_mode == AddrMode::PreIndex || d.addr_mode == AddrMode::PostIndex) {
                if (d.imm > 0) os << "ctx.x[" << static_cast<int>(d.rn) << "] += " << hex_u64(static_cast<u64>(d.imm)) << ";";
                else if (d.imm < 0) os << "ctx.x[" << static_cast<int>(d.rn) << "] -= " << hex_u64(static_cast<u64>(-d.imm)) << ";";
            }
            os << " }\n";
            break;
        }

        case Opcode::STR_SIMD: {
            const std::string ea = emit_ea_expr(d);
            os << "    { const u64 ea = " << ea << "; ";
            if (d.access_bytes == 1) os << "mem_write<u8>(mem, ea, ctx.v[" << static_cast<int>(d.rd) << "].u8_at(0)); ";
            else if (d.access_bytes == 2) os << "mem_write<u16>(mem, ea, ctx.v[" << static_cast<int>(d.rd) << "].u16_at(0)); ";
            else if (d.access_bytes == 4) os << "mem_write<u32>(mem, ea, ctx.v[" << static_cast<int>(d.rd) << "].u32_at(0)); ";
            else if (d.access_bytes == 8) os << "mem_write<u64>(mem, ea, ctx.v[" << static_cast<int>(d.rd) << "].u64_at(0)); ";
            else os << "mem_write<Vec128>(mem, ea, ctx.v[" << static_cast<int>(d.rd) << "]); ";
            if (d.addr_mode == AddrMode::PreIndex || d.addr_mode == AddrMode::PostIndex) {
                if (d.imm > 0) os << "ctx.x[" << static_cast<int>(d.rn) << "] += " << hex_u64(static_cast<u64>(d.imm)) << ";";
                else if (d.imm < 0) os << "ctx.x[" << static_cast<int>(d.rn) << "] -= " << hex_u64(static_cast<u64>(-d.imm)) << ";";
            }
            os << " }\n";
            break;
        }

        case Opcode::LDP:
        case Opcode::LDNP:
        case Opcode::LDPSW: {
            const std::string ea = emit_ea_expr(d);
            os << "    { const u64 ea = " << ea << "; ";
            if (d.op == Opcode::LDPSW) {
                os << "const u64 t0 = u64(i64(mem_read<i32>(mem, ea))), t1 = u64(i64(mem_read<i32>(mem, ea + 4))); ";
            } else if (d.access_bytes == 8) {
                os << "const u64 t0 = mem_read<u64>(mem, ea), t1 = mem_read<u64>(mem, ea + 8); ";
            } else {
                os << "const u64 t0 = u64(mem_read<u32>(mem, ea)), t1 = u64(mem_read<u32>(mem, ea + 4)); ";
            }
            if (d.addr_mode == AddrMode::PreIndex || d.addr_mode == AddrMode::PostIndex) {
                if (d.imm > 0) os << "ctx.x[" << static_cast<int>(d.rn) << "] += " << hex_u64(static_cast<u64>(d.imm)) << "; ";
                else if (d.imm < 0) os << "ctx.x[" << static_cast<int>(d.rn) << "] -= " << hex_u64(static_cast<u64>(-d.imm)) << "; ";
            }
            if (d.rd != 31) os << "ctx.x[" << static_cast<int>(d.rd) << "] = t0; ";
            else os << "(void)t0; ";
            if (d.ra != 31) os << "ctx.x[" << static_cast<int>(d.ra) << "] = t1;";
            else os << "(void)t1;";
            os << " }\n";
            break;
        }

        case Opcode::STP:
        case Opcode::STNP: {
            const std::string ea = emit_ea_expr(d);
            os << "    { const u64 ea = " << ea << "; ";
            if (d.access_bytes == 8) {
                os << "mem_write<u64>(mem, ea, " << rx64(d.rd) << "); mem_write<u64>(mem, ea + 8, " << rx64(d.ra) << "); ";
            } else {
                os << "mem_write<u32>(mem, ea, " << rx32(d.rd) << "); mem_write<u32>(mem, ea + 4, " << rx32(d.ra) << "); ";
            }
            if (d.addr_mode == AddrMode::PreIndex || d.addr_mode == AddrMode::PostIndex) {
                if (d.imm > 0) os << "ctx.x[" << static_cast<int>(d.rn) << "] += " << hex_u64(static_cast<u64>(d.imm)) << ";";
                else if (d.imm < 0) os << "ctx.x[" << static_cast<int>(d.rn) << "] -= " << hex_u64(static_cast<u64>(-d.imm)) << ";";
            }
            os << " }\n";
            break;
        }

        case Opcode::LDP_SIMD:
        case Opcode::LDNP_SIMD: {
            const std::string ea = emit_ea_expr(d);
            os << "    { const u64 ea = " << ea << "; ";
            if (d.access_bytes == 4) {
                os << "const u32 t0 = mem_read<u32>(mem, ea), t1 = mem_read<u32>(mem, ea + 4); "
                   << "ctx.v[" << static_cast<int>(d.rd) << "].set_scalar_zero<u32>(t0); "
                   << "ctx.v[" << static_cast<int>(d.ra) << "].set_scalar_zero<u32>(t1); ";
            } else if (d.access_bytes == 8) {
                os << "const u64 t0 = mem_read<u64>(mem, ea), t1 = mem_read<u64>(mem, ea + 8); "
                   << "ctx.v[" << static_cast<int>(d.rd) << "].set_scalar_zero<u64>(t0); "
                   << "ctx.v[" << static_cast<int>(d.ra) << "].set_scalar_zero<u64>(t1); ";
            } else {
                os << "const Vec128 t0 = mem_read<Vec128>(mem, ea), t1 = mem_read<Vec128>(mem, ea + 16); "
                   << "ctx.v[" << static_cast<int>(d.rd) << "] = t0; "
                   << "ctx.v[" << static_cast<int>(d.ra) << "] = t1; ";
            }
            if (d.addr_mode == AddrMode::PreIndex || d.addr_mode == AddrMode::PostIndex) {
                if (d.imm > 0) os << "ctx.x[" << static_cast<int>(d.rn) << "] += " << hex_u64(static_cast<u64>(d.imm)) << ";";
                else if (d.imm < 0) os << "ctx.x[" << static_cast<int>(d.rn) << "] -= " << hex_u64(static_cast<u64>(-d.imm)) << ";";
            }
            os << " }\n";
            break;
        }

        case Opcode::STP_SIMD:
        case Opcode::STNP_SIMD: {
            const std::string ea = emit_ea_expr(d);
            os << "    { const u64 ea = " << ea << "; ";
            if (d.access_bytes == 4) {
                os << "mem_write<u32>(mem, ea, ctx.v[" << static_cast<int>(d.rd) << "].u32_at(0)); "
                   << "mem_write<u32>(mem, ea + 4, ctx.v[" << static_cast<int>(d.ra) << "].u32_at(0)); ";
            } else if (d.access_bytes == 8) {
                os << "mem_write<u64>(mem, ea, ctx.v[" << static_cast<int>(d.rd) << "].u64_at(0)); "
                   << "mem_write<u64>(mem, ea + 8, ctx.v[" << static_cast<int>(d.ra) << "].u64_at(0)); ";
            } else {
                os << "mem_write<Vec128>(mem, ea, ctx.v[" << static_cast<int>(d.rd) << "]); "
                   << "mem_write<Vec128>(mem, ea + 16, ctx.v[" << static_cast<int>(d.ra) << "]); ";
            }
            if (d.addr_mode == AddrMode::PreIndex || d.addr_mode == AddrMode::PostIndex) {
                if (d.imm > 0) os << "ctx.x[" << static_cast<int>(d.rn) << "] += " << hex_u64(static_cast<u64>(d.imm)) << ";";
                else if (d.imm < 0) os << "ctx.x[" << static_cast<int>(d.rn) << "] -= " << hex_u64(static_cast<u64>(-d.imm)) << ";";
            }
            os << " }\n";
            break;
        }

        case Opcode::LDAR:
        case Opcode::LDLAR: {
            const std::string ea = rx64(d.rn, true);
            const char* ty = (d.access_bytes == 1) ? "u8" : (d.access_bytes == 2) ? "u16" : (d.access_bytes == 4) ? "u32" : "u64";
            emit_write_gpr(os, d.rd, d.sf, false, std::string("atomic_ldar<") + ty + ">(" + ea + ")");
            break;
        }

        case Opcode::STLR:
        case Opcode::STLLR: {
            const std::string ea = rx64(d.rn, true);
            const char* ty = (d.access_bytes == 1) ? "u8" : (d.access_bytes == 2) ? "u16" : (d.access_bytes == 4) ? "u32" : "u64";
            const std::string val = d.sf ? rx64(d.rd) : (std::string(ty) + "(" + rx32(d.rd) + ")");
            os << "    atomic_stlr<" << ty << ">(" << ea << ", " << val << ");\n";
            break;
        }

        case Opcode::LDXR:
        case Opcode::LDAXR: {
            const std::string ea = rx64(d.rn, true);
            const char* ty = (d.access_bytes == 1) ? "u8" : (d.access_bytes == 2) ? "u16" : (d.access_bytes == 4) ? "u32" : "u64";
            const bool acq = (d.op == Opcode::LDAXR);
            emit_write_gpr(os, d.rd, d.sf, false, std::string("atomic_ldxr<") + ty + ">(ctx, " + ea + ", " + (acq ? "true" : "false") + ")");
            break;
        }

        case Opcode::STXR:
        case Opcode::STLXR: {
            const std::string ea = rx64(d.rn, true);
            const char* ty = (d.access_bytes == 1) ? "u8" : (d.access_bytes == 2) ? "u16" : (d.access_bytes == 4) ? "u32" : "u64";
            const bool rel = (d.op == Opcode::STLXR);
            const std::string val = d.sf ? rx64(d.rd) : (std::string(ty) + "(" + rx32(d.rd) + ")");
            emit_write_gpr(os, d.ra, false, false, std::string("atomic_stxr<") + ty + ">(ctx, " + ea + ", " + val + ", " + (rel ? "true" : "false") + ")");
            break;
        }

        case Opcode::LDXP:
        case Opcode::LDAXP:
            os << "    { u64 p0 = 0, p1 = 0; atomic_ldxp(ctx, " << rx64(d.rn, true) << ", "
               << (d.sf ? "true" : "false") << ", p0, p1); ";
            if (d.rd != 31) os << "ctx.x[" << static_cast<int>(d.rd) << "] = p0; ";
            if (d.rm != 31) os << "ctx.x[" << static_cast<int>(d.rm) << "] = p1;";
            os << " }\n";
            break;

        case Opcode::STXP:
        case Opcode::STLXP:
            emit_write_gpr(os, d.ra, false, false,
                           "atomic_stxp(ctx, " + rx64(d.rn, true) + ", " + (d.sf ? "true" : "false") +
                               ", " + rx64(d.rd) + ", " + rx64(d.rm) + ")");
            break;

        // =====================================================================
        // Data Processing — Register
        // =====================================================================
        case Opcode::AND_REG:
        case Opcode::BIC_REG:
        case Opcode::ORR_REG:
        case Opcode::ORN_REG:
        case Opcode::EOR_REG:
        case Opcode::EON_REG:
        case Opcode::ANDS_REG:
        case Opcode::BICS_REG: {
            const std::string rm_val = (d.shift_amt == 0)
                ? (d.sf ? rx64(d.rm) : rx32(d.rm))
                : ((d.sf ? "shift64(" + rx64(d.rm) : "shift32(" + rx32(d.rm)) + ", " +
                   std::to_string(static_cast<unsigned>(d.shift_type)) + "u, " +
                   std::to_string(d.shift_amt) + "u)");
            const std::string rn_val = d.sf ? rx64(d.rn) : rx32(d.rn);
            std::string expr;
            switch (d.op) {
                case Opcode::AND_REG:  expr = "(" + rn_val + " & " + rm_val + ")"; break;
                case Opcode::BIC_REG:  expr = "(" + rn_val + " & ~(" + rm_val + "))"; break;
                case Opcode::ORR_REG:  expr = (d.rn == 31) ? rm_val : ("(" + rn_val + " | " + rm_val + ")"); break;
                case Opcode::ORN_REG:  expr = (d.rn == 31) ? ("~(" + rm_val + ")") : ("(" + rn_val + " | ~(" + rm_val + "))"); break;
                case Opcode::EOR_REG:  expr = "(" + rn_val + " ^ " + rm_val + ")"; break;
                case Opcode::EON_REG:  expr = "(" + rn_val + " ^ ~(" + rm_val + "))"; break;
                case Opcode::ANDS_REG: expr = (d.sf ? "set_nz64(" : "set_nz32(") + rn_val + " & " + rm_val + ", fn, fz, fc, fv)"; break;
                case Opcode::BICS_REG: expr = (d.sf ? "set_nz64(" : "set_nz32(") + rn_val + " & ~(" + rm_val + "), fn, fz, fc, fv)"; break;
                default: break;
            }
            emit_write_gpr(os, d.rd, d.sf, false, expr);
            break;
        }

        case Opcode::ADD_SHIFT:
        case Opcode::ADDS_SHIFT:
        case Opcode::SUB_SHIFT:
        case Opcode::SUBS_SHIFT: {
            const std::string rm_val = (d.shift_amt == 0)
                ? (d.sf ? rx64(d.rm) : rx32(d.rm))
                : ((d.sf ? "shift64(" + rx64(d.rm) : "shift32(" + rx32(d.rm)) + ", " +
                   std::to_string(static_cast<unsigned>(d.shift_type)) + "u, " +
                   std::to_string(d.shift_amt) + "u)");
            const std::string rn_val = d.sf ? rx64(d.rn) : rx32(d.rn);
            if (d.op == Opcode::ADD_SHIFT)       emit_write_gpr(os, d.rd, d.sf, false, rn_val + " + " + rm_val);
            else if (d.op == Opcode::SUB_SHIFT)  emit_write_gpr(os, d.rd, d.sf, false, rn_val + " - " + rm_val);
            else if (d.op == Opcode::ADDS_SHIFT) emit_write_gpr(os, d.rd, d.sf, false, (d.sf ? "adds64(" : "adds32(") + rn_val + ", " + rm_val + ", fn, fz, fc, fv)");
            else                                 emit_write_gpr(os, d.rd, d.sf, false, (d.sf ? "subs64(" : "subs32(") + rn_val + ", " + rm_val + ", fn, fz, fc, fv)");
            break;
        }

        case Opcode::ADD_EXT:
        case Opcode::ADDS_EXT:
        case Opcode::SUB_EXT:
        case Opcode::SUBS_EXT: {
            const std::string ext_v = "extend_val(" + rx64(d.rm) + ", " +
                                      std::to_string(static_cast<unsigned>(d.extend_type)) + "u, " +
                                      std::to_string(d.shift_amt) + "u)";
            if (d.sf) {
                const std::string rn_val = rx64(d.rn, true);
                if (d.op == Opcode::ADD_EXT)       emit_write_gpr(os, d.rd, true, true, rn_val + " + " + ext_v);
                else if (d.op == Opcode::SUB_EXT)  emit_write_gpr(os, d.rd, true, true, rn_val + " - " + ext_v);
                else if (d.op == Opcode::ADDS_EXT) emit_write_gpr(os, d.rd, true, false, "adds64(" + rn_val + ", " + ext_v + ", fn, fz, fc, fv)");
                else                               emit_write_gpr(os, d.rd, true, false, "subs64(" + rn_val + ", " + ext_v + ", fn, fz, fc, fv)");
            } else {
                const std::string rn_val = rx32(d.rn, true);
                const std::string ev32 = "u32(" + ext_v + ")";
                if (d.op == Opcode::ADD_EXT)       emit_write_gpr(os, d.rd, false, true, rn_val + " + " + ev32);
                else if (d.op == Opcode::SUB_EXT)  emit_write_gpr(os, d.rd, false, true, rn_val + " - " + ev32);
                else if (d.op == Opcode::ADDS_EXT) emit_write_gpr(os, d.rd, false, false, "adds32(" + rn_val + ", " + ev32 + ", fn, fz, fc, fv)");
                else                               emit_write_gpr(os, d.rd, false, false, "subs32(" + rn_val + ", " + ev32 + ", fn, fz, fc, fv)");
            }
            break;
        }

        case Opcode::ADC:
        case Opcode::ADCS:
        case Opcode::SBC:
        case Opcode::SBCS: {
            const bool is_sub = (d.op == Opcode::SBC || d.op == Opcode::SBCS);
            if (d.set_flags) {
                if (d.sf) emit_write_gpr(os, d.rd, true, false, (is_sub ? "sbcs64(" : "adcs64(") + rx64(d.rn) + ", " + rx64(d.rm) + ", fc, fn, fz, fc, fv)");
                else      emit_write_gpr(os, d.rd, false, false, (is_sub ? "sbcs32(" : "adcs32(") + rx32(d.rn) + ", " + rx32(d.rm) + ", fc, fn, fz, fc, fv)");
            } else {
                if (d.sf) emit_write_gpr(os, d.rd, true, false, is_sub ? (rx64(d.rn) + " + ~" + rx64(d.rm) + " + u64(fc)") : (rx64(d.rn) + " + " + rx64(d.rm) + " + u64(fc)"));
                else      emit_write_gpr(os, d.rd, false, false, is_sub ? (rx32(d.rn) + " + ~" + rx32(d.rm) + " + u32(fc)") : (rx32(d.rn) + " + " + rx32(d.rm) + " + u32(fc)"));
            }
            break;
        }

        case Opcode::CCMP_IMM:
        case Opcode::CCMN_IMM:
        case Opcode::CCMP_REG:
        case Opcode::CCMN_REG: {
            const bool is_cmn = (d.op == Opcode::CCMN_IMM || d.op == Opcode::CCMN_REG);
            const bool is_imm = (d.op == Opcode::CCMP_IMM || d.op == Opcode::CCMN_IMM);
            if (d.sf) {
                const std::string rhs = is_imm ? hex_u64(d.uimm) : rx64(d.rm);
                os << "    ccmp64(" << rx64(d.rn) << ", " << rhs << ", " << static_cast<unsigned>(d.nzcv) << "u, "
                   << static_cast<unsigned>(d.cond) << "u, " << (is_cmn ? "true" : "false") << ", fn, fz, fc, fv);\n";
            } else {
                const std::string rhs = is_imm ? hex_u32(static_cast<u32>(d.uimm)) : rx32(d.rm);
                os << "    ccmp32(" << rx32(d.rn) << ", " << rhs << ", " << static_cast<unsigned>(d.nzcv) << "u, "
                   << static_cast<unsigned>(d.cond) << "u, " << (is_cmn ? "true" : "false") << ", fn, fz, fc, fv);\n";
            }
            break;
        }

        case Opcode::CSEL:
        case Opcode::CSINC:
        case Opcode::CSINV:
        case Opcode::CSNEG: {
            const std::string a = d.sf ? rx64(d.rn) : rx32(d.rn);
            const std::string b = d.sf ? rx64(d.rm) : rx32(d.rm);
            std::string fb = b;
            if (d.op == Opcode::CSINC) fb = "(" + b + " + 1)";
            else if (d.op == Opcode::CSINV) fb = "(~" + b + ")";
            else if (d.op == Opcode::CSNEG) fb = "(0 - " + b + ")";
            emit_write_gpr(os, d.rd, d.sf, false, "(" + cond_expr(d.cond) + " ? (" + a + ") : " + fb + ")");
            break;
        }

        case Opcode::UDIV:
            if (d.sf) emit_write_gpr(os, d.rd, true, false, "udiv64(" + rx64(d.rn) + ", " + rx64(d.rm) + ")");
            else      emit_write_gpr(os, d.rd, false, false, "udiv32(" + rx32(d.rn) + ", " + rx32(d.rm) + ")");
            break;

        case Opcode::SDIV:
            if (d.sf) emit_write_gpr(os, d.rd, true, false, "sdiv64(" + rx64(d.rn) + ", " + rx64(d.rm) + ")");
            else      emit_write_gpr(os, d.rd, false, false, "sdiv32(" + rx32(d.rn) + ", " + rx32(d.rm) + ")");
            break;

        case Opcode::LSLV:
            if (d.sf) emit_write_gpr(os, d.rd, true, false, rx64(d.rn) + " << (" + rx64(d.rm) + " & 63u)");
            else      emit_write_gpr(os, d.rd, false, false, rx32(d.rn) + " << (" + rx32(d.rm) + " & 31u)");
            break;

        case Opcode::LSRV:
            if (d.sf) emit_write_gpr(os, d.rd, true, false, rx64(d.rn) + " >> (" + rx64(d.rm) + " & 63u)");
            else      emit_write_gpr(os, d.rd, false, false, rx32(d.rn) + " >> (" + rx32(d.rm) + " & 31u)");
            break;

        case Opcode::ASRV:
            if (d.sf) emit_write_gpr(os, d.rd, true, false, "u64(i64(" + rx64(d.rn) + ") >> (" + rx64(d.rm) + " & 63u))");
            else      emit_write_gpr(os, d.rd, false, false, "u32(i32(" + rx32(d.rn) + ") >> (" + rx32(d.rm) + " & 31u))");
            break;

        case Opcode::RORV:
            if (d.sf) emit_write_gpr(os, d.rd, true, false, "std::rotr(" + rx64(d.rn) + ", int(" + rx64(d.rm) + " & 63u))");
            else      emit_write_gpr(os, d.rd, false, false, "std::rotr(" + rx32(d.rn) + ", int(" + rx32(d.rm) + " & 31u))");
            break;

        case Opcode::RBIT:
            emit_write_gpr(os, d.rd, d.sf, false, (d.sf ? "rbit64(" + rx64(d.rn) : "rbit32(" + rx32(d.rn)) + ")");
            break;

        case Opcode::REV16:
            emit_write_gpr(os, d.rd, d.sf, false, (d.sf ? "rev16_64(" + rx64(d.rn) : "rev16_32(" + rx32(d.rn)) + ")");
            break;

        case Opcode::REV32:
            emit_write_gpr(os, d.rd, true, false, "rev32_64(" + rx64(d.rn) + ")");
            break;

        case Opcode::REV:
            emit_write_gpr(os, d.rd, d.sf, false, (d.sf ? "rev64(" + rx64(d.rn) : "rev32_32(" + rx32(d.rn)) + ")");
            break;

        case Opcode::CLZ:
            emit_write_gpr(os, d.rd, d.sf, false, (d.sf ? "clz64(" + rx64(d.rn) : "clz32(" + rx32(d.rn)) + ")");
            break;

        case Opcode::CLS:
            emit_write_gpr(os, d.rd, d.sf, false, (d.sf ? "cls64(" + rx64(d.rn) : "cls32(" + rx32(d.rn)) + ")");
            break;

        case Opcode::MADD:
            if (d.sf) emit_write_gpr(os, d.rd, true, false, rx64(d.ra) + " + " + rx64(d.rn) + " * " + rx64(d.rm));
            else      emit_write_gpr(os, d.rd, false, false, rx32(d.ra) + " + " + rx32(d.rn) + " * " + rx32(d.rm));
            break;

        case Opcode::MSUB:
            if (d.sf) emit_write_gpr(os, d.rd, true, false, rx64(d.ra) + " - " + rx64(d.rn) + " * " + rx64(d.rm));
            else      emit_write_gpr(os, d.rd, false, false, rx32(d.ra) + " - " + rx32(d.rn) + " * " + rx32(d.rm));
            break;

        case Opcode::SMADDL:
            emit_write_gpr(os, d.rd, true, false, rx64(d.ra) + " + u64(i64(i32(" + rx32(d.rn) + ")) * i64(i32(" + rx32(d.rm) + ")))");
            break;

        case Opcode::SMSUBL:
            emit_write_gpr(os, d.rd, true, false, rx64(d.ra) + " - u64(i64(i32(" + rx32(d.rn) + ")) * i64(i32(" + rx32(d.rm) + ")))");
            break;

        case Opcode::UMADDL:
            emit_write_gpr(os, d.rd, true, false, rx64(d.ra) + " + u64(" + rx32(d.rn) + ") * u64(" + rx32(d.rm) + ")");
            break;

        case Opcode::UMSUBL:
            emit_write_gpr(os, d.rd, true, false, rx64(d.ra) + " - u64(" + rx32(d.rn) + ") * u64(" + rx32(d.rm) + ")");
            break;

        case Opcode::SMULH:
            emit_write_gpr(os, d.rd, true, false, "smulh64(" + rx64(d.rn) + ", " + rx64(d.rm) + ")");
            break;

        case Opcode::UMULH:
            emit_write_gpr(os, d.rd, true, false, "umulh64(" + rx64(d.rn) + ", " + rx64(d.rm) + ")");
            break;

        // =====================================================================
        // Scalar Floating-Point
        // =====================================================================
        case Opcode::FMOV_IMM:
            if (d.elem_size == 3)
                os << "    ctx.v[" << static_cast<int>(d.rd) << "].set_scalar_zero<u64>(" << hex_u64(d.uimm) << ");\n";
            else
                os << "    ctx.v[" << static_cast<int>(d.rd) << "].set_scalar_zero<u32>(" << hex_u32(static_cast<u32>(d.uimm)) << ");\n";
            break;

        case Opcode::FMOV_REG:
            if (d.elem_size == 3)
                os << "    ctx.v[" << static_cast<int>(d.rd) << "].set_scalar_zero<u64>(ctx.v[" << static_cast<int>(d.rn) << "].u64_at(0));\n";
            else
                os << "    ctx.v[" << static_cast<int>(d.rd) << "].set_scalar_zero<u32>(ctx.v[" << static_cast<int>(d.rn) << "].u32_at(0));\n";
            break;

        case Opcode::FMOV_FP_TO_GPR:
            if (d.elem_index == 1)
                emit_write_gpr(os, d.rd, true, false, "ctx.v[" + std::to_string(d.rn) + "].u64_at(1)");
            else if (d.sf)
                emit_write_gpr(os, d.rd, true, false, "ctx.v[" + std::to_string(d.rn) + "].u64_at(0)");
            else
                emit_write_gpr(os, d.rd, false, false, "ctx.v[" + std::to_string(d.rn) + "].u32_at(0)");
            break;

        case Opcode::FMOV_GPR_TO_FP:
            if (d.elem_index == 1)
                os << "    ctx.v[" << static_cast<int>(d.rd) << "].set_u64(1, " << rx64(d.rn) << ");\n";
            else if (d.sf)
                os << "    ctx.v[" << static_cast<int>(d.rd) << "].set_scalar_zero<u64>(" << rx64(d.rn) << ");\n";
            else
                os << "    ctx.v[" << static_cast<int>(d.rd) << "].set_scalar_zero<u32>(" << rx32(d.rn) << ");\n";
            break;

        case Opcode::FABS:
        case Opcode::FNEG:
        case Opcode::FSQRT:
        case Opcode::FRINTN:
        case Opcode::FRINTP:
        case Opcode::FRINTM:
        case Opcode::FRINTZ:
        case Opcode::FRINTA:
        case Opcode::FRINTX:
        case Opcode::FRINTI: {
            const bool is_d = (d.elem_size == 3);
            const std::string src = "ctx.v[" + std::to_string(d.rn) + (is_d ? "].f64_at(0)" : "].f32_at(0)");
            std::string expr;
            switch (d.op) {
                case Opcode::FABS:   expr = "std::fabs(" + src + ")"; break;
                case Opcode::FNEG:   expr = "(-" + src + ")"; break;
                case Opcode::FSQRT:  expr = "std::sqrt(" + src + ")"; break;
                case Opcode::FRINTM: expr = "std::floor(" + src + ")"; break;
                case Opcode::FRINTP: expr = "std::ceil(" + src + ")"; break;
                case Opcode::FRINTZ: expr = "std::trunc(" + src + ")"; break;
                case Opcode::FRINTA: expr = "std::round(" + src + ")"; break;
                default:             expr = "std::rint(" + src + ")"; break;
            }
            os << "    ctx.v[" << static_cast<int>(d.rd) << "].set_scalar_zero<" << (is_d ? "double" : "float")
               << ">(" << expr << ");\n";
            break;
        }

        case Opcode::FCVT: {
            const bool src_d = (d.elem_size == 3);
            const bool dst_d = (d.uimm == 1);
            const std::string src = "ctx.v[" + std::to_string(d.rn) + (src_d ? "].f64_at(0)" : "].f32_at(0)");
            if (dst_d) os << "    ctx.v[" << static_cast<int>(d.rd) << "].set_scalar_zero<double>(double(" << src << "));\n";
            else       os << "    ctx.v[" << static_cast<int>(d.rd) << "].set_scalar_zero<float>(float(" << src << "));\n";
            break;
        }

        case Opcode::FADD:
        case Opcode::FSUB:
        case Opcode::FMUL:
        case Opcode::FDIV:
        case Opcode::FNMUL:
        case Opcode::FMAX:
        case Opcode::FMIN:
        case Opcode::FMAXNM:
        case Opcode::FMINNM: {
            const bool is_d = (d.elem_size == 3);
            const std::string a = "ctx.v[" + std::to_string(d.rn) + (is_d ? "].f64_at(0)" : "].f32_at(0)");
            const std::string b = "ctx.v[" + std::to_string(d.rm) + (is_d ? "].f64_at(0)" : "].f32_at(0)");
            std::string expr;
            switch (d.op) {
                case Opcode::FADD:   expr = a + " + " + b; break;
                case Opcode::FSUB:   expr = a + " - " + b; break;
                case Opcode::FMUL:   expr = a + " * " + b; break;
                case Opcode::FDIV:   expr = a + " / " + b; break;
                case Opcode::FNMUL:  expr = "-(" + a + " * " + b + ")"; break;
                case Opcode::FMAX:   expr = "fmax_arm(" + a + ", " + b + ")"; break;
                case Opcode::FMIN:   expr = "fmin_arm(" + a + ", " + b + ")"; break;
                case Opcode::FMAXNM: expr = "fmaxnm_arm(" + a + ", " + b + ")"; break;
                case Opcode::FMINNM: expr = "fminnm_arm(" + a + ", " + b + ")"; break;
                default: break;
            }
            os << "    ctx.v[" << static_cast<int>(d.rd) << "].set_scalar_zero<" << (is_d ? "double" : "float")
               << ">(" << expr << ");\n";
            break;
        }

        case Opcode::FMADD:
        case Opcode::FMSUB:
        case Opcode::FNMADD:
        case Opcode::FNMSUB: {
            const bool is_d = (d.elem_size == 3);
            const std::string a = "ctx.v[" + std::to_string(d.ra) + (is_d ? "].f64_at(0)" : "].f32_at(0)");
            const std::string n = "ctx.v[" + std::to_string(d.rn) + (is_d ? "].f64_at(0)" : "].f32_at(0)");
            const std::string m = "ctx.v[" + std::to_string(d.rm) + (is_d ? "].f64_at(0)" : "].f32_at(0)");
            std::string expr;
            if (d.op == Opcode::FMADD) expr = "std::fma(" + n + ", " + m + ", " + a + ")";
            else if (d.op == Opcode::FMSUB) expr = "std::fma(-" + n + ", " + m + ", " + a + ")";
            else if (d.op == Opcode::FNMADD) expr = "std::fma(-" + n + ", " + m + ", -" + a + ")";
            else expr = "std::fma(" + n + ", " + m + ", -" + a + ")";
            os << "    ctx.v[" << static_cast<int>(d.rd) << "].set_scalar_zero<" << (is_d ? "double" : "float")
               << ">(" << expr << ");\n";
            break;
        }

        case Opcode::FCMP:
        case Opcode::FCMPE: {
            const bool is_d = (d.elem_size == 3);
            const std::string a = "ctx.v[" + std::to_string(d.rn) + (is_d ? "].f64_at(0)" : "].f32_at(0)");
            const std::string b = (d.uimm & 1u) ? (is_d ? "0.0" : "0.0f")
                                                : ("ctx.v[" + std::to_string(d.rm) + (is_d ? "].f64_at(0)" : "].f32_at(0)"));
            os << "    fcmp(" << a << ", " << b << ", fn, fz, fc, fv);\n";
            break;
        }

        case Opcode::FCCMP:
        case Opcode::FCCMPE: {
            const bool is_d = (d.elem_size == 3);
            const std::string a = "ctx.v[" + std::to_string(d.rn) + (is_d ? "].f64_at(0)" : "].f32_at(0)");
            const std::string b = "ctx.v[" + std::to_string(d.rm) + (is_d ? "].f64_at(0)" : "].f32_at(0)");
            os << "    fccmp(" << a << ", " << b << ", " << static_cast<unsigned>(d.nzcv) << "u, "
               << static_cast<unsigned>(d.cond) << "u, fn, fz, fc, fv);\n";
            break;
        }

        case Opcode::FCSEL: {
            const bool is_d = (d.elem_size == 3);
            const std::string a = "ctx.v[" + std::to_string(d.rn) + (is_d ? "].u64_at(0)" : "].u32_at(0)");
            const std::string b = "ctx.v[" + std::to_string(d.rm) + (is_d ? "].u64_at(0)" : "].u32_at(0)");
            os << "    ctx.v[" << static_cast<int>(d.rd) << "].set_scalar_zero<" << (is_d ? "u64" : "u32")
               << ">(" << cond_expr(d.cond) << " ? " << a << " : " << b << ");\n";
            break;
        }

        case Opcode::SCVTF_INT:
        case Opcode::UCVTF_INT: {
            const bool is_d = (d.elem_size == 3);
            const bool is_u = (d.op == Opcode::UCVTF_INT);
            std::string iv;
            if (d.sf) iv = is_u ? rx64(d.rn) : ("i64(" + rx64(d.rn) + ")");
            else      iv = is_u ? rx32(d.rn) : ("i32(" + rx32(d.rn) + ")");
            os << "    ctx.v[" << static_cast<int>(d.rd) << "].set_scalar_zero<" << (is_d ? "double" : "float")
               << ">(" << (is_d ? "double(" : "float(") << iv << "));\n";
            break;
        }

        case Opcode::FCVTZS:
        case Opcode::FCVTZU:
        case Opcode::FCVTMS:
        case Opcode::FCVTMU:
        case Opcode::FCVTPS:
        case Opcode::FCVTPU:
        case Opcode::FCVTNS:
        case Opcode::FCVTNU:
        case Opcode::FCVTAS:
        case Opcode::FCVTAU:
        case Opcode::FCVTZS_FIXED:
        case Opcode::FCVTZU_FIXED: {
            const bool is_d = (d.elem_size == 3);
            const bool is_u = (d.op == Opcode::FCVTZU || d.op == Opcode::FCVTMU || d.op == Opcode::FCVTPU ||
                               d.op == Opcode::FCVTNU || d.op == Opcode::FCVTAU || d.op == Opcode::FCVTZU_FIXED);
            u8 rmode = 0;
            if (d.op == Opcode::FCVTMS || d.op == Opcode::FCVTMU) rmode = 1;
            else if (d.op == Opcode::FCVTPS || d.op == Opcode::FCVTPU) rmode = 2;
            else if (d.op == Opcode::FCVTNS || d.op == Opcode::FCVTNU) rmode = 3;
            else if (d.op == Opcode::FCVTAS || d.op == Opcode::FCVTAU) rmode = 4;
            std::string fv = "double(ctx.v[" + std::to_string(d.rn) + (is_d ? "].f64_at(0))" : "].f32_at(0))");
            if (d.op == Opcode::FCVTZS_FIXED || d.op == Opcode::FCVTZU_FIXED) {
                fv = "std::ldexp(" + fv + ", " + std::to_string(d.fbits) + ")";
            }
            const char* fn_name = d.sf ? (is_u ? "fcvt_to_u64" : "fcvt_to_i64")
                                       : (is_u ? "fcvt_to_u32" : "fcvt_to_i32");
            emit_write_gpr(os, d.rd, d.sf, false, std::string(fn_name) + "(" + fv + ", " + std::to_string(rmode) + "u)");
            break;
        }

        // =====================================================================
        // Advanced SIMD (NEON) — Structure Loads/Stores & Data Processing
        // =====================================================================
        case Opcode::SIMD_LD1_SINGLE: {
            const unsigned eb = 1u << d.elem_size;
            const char* ty = (eb == 1) ? "u8" : (eb == 2) ? "u16" : (eb == 4) ? "u32" : "u64";
            os << "    { const u64 ea = " << rx64(d.rn, true) << "; "
               << "ctx.v[" << static_cast<int>(d.rd) << "].set<" << ty << ">(" << static_cast<unsigned>(d.elem_index)
               << "u, mem_read<" << ty << ">(mem, ea)); ";
            if (d.addr_mode == AddrMode::PostIndex) {
                if (d.rm == 31) os << "ctx.x[" << static_cast<int>(d.rn) << "] += " << eb << "u;";
                else os << "ctx.x[" << static_cast<int>(d.rn) << "] += " << rx64(d.rm) << ";";
            }
            os << " }\n";
            break;
        }

        case Opcode::SIMD_ST1_SINGLE: {
            const unsigned eb = 1u << d.elem_size;
            const char* ty = (eb == 1) ? "u8" : (eb == 2) ? "u16" : (eb == 4) ? "u32" : "u64";
            os << "    { const u64 ea = " << rx64(d.rn, true) << "; "
               << "mem_write<" << ty << ">(mem, ea, ctx.v[" << static_cast<int>(d.rd) << "].get<" << ty << ">("
               << static_cast<unsigned>(d.elem_index) << "u)); ";
            if (d.addr_mode == AddrMode::PostIndex) {
                if (d.rm == 31) os << "ctx.x[" << static_cast<int>(d.rn) << "] += " << eb << "u;";
                else os << "ctx.x[" << static_cast<int>(d.rn) << "] += " << rx64(d.rm) << ";";
            }
            os << " }\n";
            break;
        }

        case Opcode::SIMD_LD1R: {
            const unsigned eb = 1u << d.elem_size;
            const char* ty = (eb == 1) ? "u8" : (eb == 2) ? "u16" : (eb == 4) ? "u32" : "u64";
            os << "    { const u64 ea = " << rx64(d.rn, true) << "; "
               << "ctx.v[" << static_cast<int>(d.rd) << "] = simd_dup_gpr(u64(mem_read<" << ty << ">(mem, ea)), "
               << static_cast<unsigned>(d.elem_size) << "u, " << (d.q ? "true" : "false") << "); ";
            if (d.addr_mode == AddrMode::PostIndex) {
                if (d.rm == 31) os << "ctx.x[" << static_cast<int>(d.rn) << "] += " << eb << "u;";
                else os << "ctx.x[" << static_cast<int>(d.rn) << "] += " << rx64(d.rm) << ";";
            }
            os << " }\n";
            break;
        }

        case Opcode::SIMD_LD4_MULT:
            os << "    { const u64 ea = " << rx64(d.rn, true) << "; simd_ld4_mult(ctx, "
               << static_cast<unsigned>(d.rd) << "u, ea, " << static_cast<unsigned>(d.elem_size) << "u, "
               << (d.q ? "true" : "false") << "); ";
            if (d.addr_mode == AddrMode::PostIndex) {
                if (d.rm == 31) os << "ctx.x[" << static_cast<int>(d.rn) << "] += " << static_cast<unsigned>(d.access_bytes) << "u;";
                else os << "ctx.x[" << static_cast<int>(d.rn) << "] += " << rx64(d.rm) << ";";
            }
            os << " }\n";
            break;

        case Opcode::SIMD_MOVI:
        case Opcode::SIMD_MVNI:
        case Opcode::SIMD_FMOV_IMM:
            os << "    ctx.v[" << static_cast<int>(d.rd) << "] = simd_movi(" << hex_u64(d.uimm) << ", "
               << (d.q ? "true" : "false") << ", " << (d.op == Opcode::SIMD_MVNI ? "true" : "false") << ");\n";
            break;

        case Opcode::SIMD_AND: case Opcode::SIMD_BIC: case Opcode::SIMD_ORR: case Opcode::SIMD_ORN:
        case Opcode::SIMD_EOR: case Opcode::SIMD_BSL: case Opcode::SIMD_BIT: case Opcode::SIMD_BIF: {
            u8 mode = 0;
            if (d.op == Opcode::SIMD_BIC) mode = 1;
            else if (d.op == Opcode::SIMD_ORR) mode = 2;
            else if (d.op == Opcode::SIMD_ORN) mode = 3;
            else if (d.op == Opcode::SIMD_EOR) mode = 4;
            else if (d.op == Opcode::SIMD_BSL) mode = 5;
            else if (d.op == Opcode::SIMD_BIT) mode = 6;
            else if (d.op == Opcode::SIMD_BIF) mode = 7;
            if (d.op == Opcode::SIMD_ORR && d.rn == d.rm) {
                // Fast path for MOV Vd, Vn (50k occurrences in main!)
                if (d.q) os << "    ctx.v[" << static_cast<int>(d.rd) << "] = ctx.v[" << static_cast<int>(d.rn) << "];\n";
                else os << "    ctx.v[" << static_cast<int>(d.rd) << "].set_scalar_zero<u64>(ctx.v[" << static_cast<int>(d.rn) << "].u64_at(0));\n";
            } else {
                os << "    ctx.v[" << static_cast<int>(d.rd) << "] = simd_bitop(ctx.v[" << static_cast<int>(d.rn)
                   << "], ctx.v[" << static_cast<int>(d.rm) << "], ctx.v[" << static_cast<int>(d.rd) << "], "
                   << (d.q ? "true" : "false") << ", " << static_cast<unsigned>(mode) << "u);\n";
            }
            break;
        }

        case Opcode::SIMD_NOT:
            os << "    ctx.v[" << static_cast<int>(d.rd) << "] = simd_not(ctx.v[" << static_cast<int>(d.rn)
               << "], " << (d.q ? "true" : "false") << ");\n";
            break;

        case Opcode::SIMD_DUP_ELEM:
            os << "    ctx.v[" << static_cast<int>(d.rd) << "] = simd_dup_elem(ctx.v[" << static_cast<int>(d.rn)
               << "], " << static_cast<unsigned>(d.elem_size) << "u, " << static_cast<unsigned>(d.elem_index)
               << "u, " << (d.q ? "true" : "false") << ");\n";
            break;

        case Opcode::SIMD_DUP_GPR:
            os << "    ctx.v[" << static_cast<int>(d.rd) << "] = simd_dup_gpr(" << rx64(d.rn)
               << ", " << static_cast<unsigned>(d.elem_size) << "u, " << (d.q ? "true" : "false") << ");\n";
            break;

        case Opcode::SIMD_INS_ELEM:
            os << "    simd_ins_elem(ctx.v[" << static_cast<int>(d.rd) << "], ctx.v[" << static_cast<int>(d.rn)
               << "], " << static_cast<unsigned>(d.elem_size) << "u, " << static_cast<unsigned>(d.elem_index)
               << "u, " << static_cast<unsigned>(d.elem_index2) << "u);\n";
            break;

        case Opcode::SIMD_INS_GPR:
            os << "    simd_ins_gpr(ctx.v[" << static_cast<int>(d.rd) << "], " << rx64(d.rn)
               << ", " << static_cast<unsigned>(d.elem_size) << "u, " << static_cast<unsigned>(d.elem_index) << "u);\n";
            break;

        case Opcode::SIMD_UMOV:
            emit_write_gpr(os, d.rd, d.sf, false, "simd_umov(ctx.v[" + std::to_string(d.rn) + "], " +
                           std::to_string(d.elem_size) + "u, " + std::to_string(d.elem_index) + "u)");
            break;

        case Opcode::SIMD_SMOV:
            emit_write_gpr(os, d.rd, d.sf, false, "simd_smov(ctx.v[" + std::to_string(d.rn) + "], " +
                           std::to_string(d.elem_size) + "u, " + std::to_string(d.elem_index) + "u, " +
                           (d.sf ? "true" : "false") + ")");
            break;

        case Opcode::SIMD_EXT:
            os << "    ctx.v[" << static_cast<int>(d.rd) << "] = simd_ext(ctx.v[" << static_cast<int>(d.rn)
               << "], ctx.v[" << static_cast<int>(d.rm) << "], " << static_cast<unsigned>(d.elem_index)
               << "u, " << (d.q ? "true" : "false") << ");\n";
            break;

        case Opcode::SIMD_REV64:
            os << "    ctx.v[" << static_cast<int>(d.rd) << "] = simd_rev64(ctx.v[" << static_cast<int>(d.rn)
               << "], " << static_cast<unsigned>(d.elem_size) << "u, " << (d.q ? "true" : "false") << ");\n";
            break;

        case Opcode::SIMD_TBL:
            os << "    ctx.v[" << static_cast<int>(d.rd) << "] = simd_tbl(ctx, " << static_cast<unsigned>(d.rn)
               << "u, " << static_cast<unsigned>(d.reg_count) << "u, ctx.v[" << static_cast<int>(d.rm)
               << "], " << (d.q ? "true" : "false") << ");\n";
            break;

        case Opcode::SIMD_UZP1: case Opcode::SIMD_TRN1: case Opcode::SIMD_ZIP1:
        case Opcode::SIMD_UZP2: case Opcode::SIMD_TRN2: case Opcode::SIMD_ZIP2: {
            u8 kind = 0;
            if (d.op == Opcode::SIMD_TRN1) kind = 1;
            else if (d.op == Opcode::SIMD_ZIP1) kind = 2;
            else if (d.op == Opcode::SIMD_UZP2) kind = 3;
            else if (d.op == Opcode::SIMD_TRN2) kind = 4;
            else if (d.op == Opcode::SIMD_ZIP2) kind = 5;
            os << "    ctx.v[" << static_cast<int>(d.rd) << "] = simd_permute(ctx.v[" << static_cast<int>(d.rn)
               << "], ctx.v[" << static_cast<int>(d.rm) << "], " << static_cast<unsigned>(d.elem_size)
               << "u, " << (d.q ? "true" : "false") << ", " << static_cast<unsigned>(kind) << "u);\n";
            break;
        }

        case Opcode::SIMD_FADD: case Opcode::SIMD_FSUB: case Opcode::SIMD_FMUL: case Opcode::SIMD_FDIV:
        case Opcode::SIMD_FMAX: case Opcode::SIMD_FMIN: case Opcode::SIMD_FADDP:
        case Opcode::SIMD_FRECPS: case Opcode::SIMD_FRSQRTS: {
            u8 mode = 0;
            if (d.op == Opcode::SIMD_FSUB) mode = 1;
            else if (d.op == Opcode::SIMD_FMUL) mode = 2;
            else if (d.op == Opcode::SIMD_FDIV) mode = 3;
            else if (d.op == Opcode::SIMD_FMAX) mode = 4;
            else if (d.op == Opcode::SIMD_FMIN) mode = 5;
            else if (d.op == Opcode::SIMD_FADDP) mode = 6;
            else if (d.op == Opcode::SIMD_FRECPS) mode = 7;
            else if (d.op == Opcode::SIMD_FRSQRTS) mode = 8;
            os << "    ctx.v[" << static_cast<int>(d.rd) << "] = simd_fp_bin(ctx.v[" << static_cast<int>(d.rn)
               << "], ctx.v[" << static_cast<int>(d.rm) << "], " << static_cast<unsigned>(d.elem_size)
               << "u, " << (d.q ? "true" : "false") << ", " << static_cast<unsigned>(mode) << "u);\n";
            break;
        }

        case Opcode::SIMD_FMLA:
        case Opcode::SIMD_FMLS:
            os << "    ctx.v[" << static_cast<int>(d.rd) << "] = simd_fp_mla(ctx.v[" << static_cast<int>(d.rd)
               << "], ctx.v[" << static_cast<int>(d.rn) << "], ctx.v[" << static_cast<int>(d.rm) << "], "
               << static_cast<unsigned>(d.elem_size) << "u, " << (d.q ? "true" : "false") << ", "
               << (d.op == Opcode::SIMD_FMLS ? "true" : "false") << ");\n";
            break;

        case Opcode::SIMD_FMUL_ELEM:
        case Opcode::SIMD_FMLA_ELEM:
        case Opcode::SIMD_FMLS_ELEM: {
            const u8 mode = (d.op == Opcode::SIMD_FMUL_ELEM) ? 0u : (d.op == Opcode::SIMD_FMLA_ELEM ? 1u : 2u);
            os << "    ctx.v[" << static_cast<int>(d.rd) << "] = simd_fp_elem(ctx.v[" << static_cast<int>(d.rd)
               << "], ctx.v[" << static_cast<int>(d.rn) << "], ctx.v[" << static_cast<int>(d.rm) << "], "
               << static_cast<unsigned>(d.elem_size) << "u, " << static_cast<unsigned>(d.elem_index) << "u, "
               << (d.q ? "true" : "false") << ", " << static_cast<unsigned>(mode) << "u);\n";
            break;
        }

        case Opcode::SIMD_FABS: case Opcode::SIMD_FNEG: case Opcode::SIMD_FSQRT:
        case Opcode::SIMD_SCVTF: case Opcode::SIMD_UCVTF:
        case Opcode::SIMD_FRECPE: case Opcode::SIMD_FRSQRTE: {
            u8 mode = 0;
            if (d.op == Opcode::SIMD_FNEG) mode = 1;
            else if (d.op == Opcode::SIMD_FSQRT) mode = 2;
            else if (d.op == Opcode::SIMD_SCVTF) mode = 3;
            else if (d.op == Opcode::SIMD_UCVTF) mode = 4;
            else if (d.op == Opcode::SIMD_FRECPE) mode = 5;
            else if (d.op == Opcode::SIMD_FRSQRTE) mode = 6;
            os << "    ctx.v[" << static_cast<int>(d.rd) << "] = simd_fp_unary(ctx.v[" << static_cast<int>(d.rn)
               << "], " << static_cast<unsigned>(d.elem_size) << "u, " << (d.q ? "true" : "false")
               << ", " << static_cast<unsigned>(mode) << "u);\n";
            break;
        }

        case Opcode::SIMD_FCMEQ: case Opcode::SIMD_FCMGE: case Opcode::SIMD_FCMGT:
        case Opcode::SIMD_FCMEQ0: case Opcode::SIMD_FCMGE0: case Opcode::SIMD_FCMGT0:
        case Opcode::SIMD_FCMLE0: case Opcode::SIMD_FCMLT0: {
            const bool vs0 = (d.op == Opcode::SIMD_FCMEQ0 || d.op == Opcode::SIMD_FCMGE0 ||
                              d.op == Opcode::SIMD_FCMGT0 || d.op == Opcode::SIMD_FCMLE0 || d.op == Opcode::SIMD_FCMLT0);
            u8 mode = 0;
            if (d.op == Opcode::SIMD_FCMGE || d.op == Opcode::SIMD_FCMGE0) mode = 1;
            else if (d.op == Opcode::SIMD_FCMGT || d.op == Opcode::SIMD_FCMGT0) mode = 2;
            else if (d.op == Opcode::SIMD_FCMLE0) mode = 3;
            else if (d.op == Opcode::SIMD_FCMLT0) mode = 4;
            os << "    ctx.v[" << static_cast<int>(d.rd) << "] = simd_fp_cmp(ctx.v[" << static_cast<int>(d.rn)
               << "], ctx.v[" << static_cast<int>(vs0 ? d.rn : d.rm) << "], " << static_cast<unsigned>(d.elem_size)
               << "u, " << (d.q ? "true" : "false") << ", " << static_cast<unsigned>(mode) << "u, "
               << (vs0 ? "true" : "false") << ");\n";
            break;
        }

        case Opcode::SIMD_ADD: case Opcode::SIMD_SUB: case Opcode::SIMD_CMEQ:
        case Opcode::SIMD_CMGT: case Opcode::SIMD_CMHI: {
            u8 mode = 0;
            if (d.op == Opcode::SIMD_SUB) mode = 1;
            else if (d.op == Opcode::SIMD_CMEQ) mode = 2;
            else if (d.op == Opcode::SIMD_CMGT) mode = 3;
            else if (d.op == Opcode::SIMD_CMHI) mode = 4;
            os << "    ctx.v[" << static_cast<int>(d.rd) << "] = simd_int_bin(ctx.v[" << static_cast<int>(d.rn)
               << "], ctx.v[" << static_cast<int>(d.rm) << "], " << static_cast<unsigned>(d.elem_size)
               << "u, " << (d.q ? "true" : "false") << ", " << static_cast<unsigned>(mode) << "u);\n";
            break;
        }

        case Opcode::SIMD_SHL: case Opcode::SIMD_SSHR: case Opcode::SIMD_SRSHR:
        case Opcode::SIMD_SSHLL: case Opcode::SIMD_USHLL: case Opcode::SIMD_FCVTZS_FIXED: {
            u8 mode = 0;
            if (d.op == Opcode::SIMD_SSHR) mode = 1;
            else if (d.op == Opcode::SIMD_SRSHR) mode = 2;
            else if (d.op == Opcode::SIMD_SSHLL) mode = 3;
            else if (d.op == Opcode::SIMD_USHLL) mode = 4;
            else if (d.op == Opcode::SIMD_FCVTZS_FIXED) mode = 6;
            os << "    ctx.v[" << static_cast<int>(d.rd) << "] = simd_shift_imm(ctx.v[" << static_cast<int>(d.rn)
               << "], " << static_cast<unsigned>(d.uimm) << "u, " << (d.q ? "true" : "false")
               << ", " << static_cast<unsigned>(mode) << "u);\n";
            break;
        }

        case Opcode::SIMD_SQRSHRN:
            if (d.q) {
                os << "    ctx.v[" << static_cast<int>(d.rd) << "].set_u64(1, simd_shift_imm(ctx.v["
                   << static_cast<int>(d.rn) << "], " << static_cast<unsigned>(d.uimm) << "u, false, 5u).u64_at(0));\n";
            } else {
                os << "    ctx.v[" << static_cast<int>(d.rd) << "] = simd_shift_imm(ctx.v["
                   << static_cast<int>(d.rn) << "], " << static_cast<unsigned>(d.uimm) << "u, false, 5u);\n";
            }
            break;

        case Opcode::SIMD_SMULL:
        case Opcode::SIMD_SMLSL:
            os << "    ctx.v[" << static_cast<int>(d.rd) << "] = simd_smull(ctx.v[" << static_cast<int>(d.rd)
               << "], ctx.v[" << static_cast<int>(d.rn) << "], ctx.v[" << static_cast<int>(d.rm) << "], "
               << static_cast<unsigned>(d.elem_size) << "u, " << (d.q ? "true" : "false") << ", "
               << (d.op == Opcode::SIMD_SMLSL ? "true" : "false") << ");\n";
            break;

        case Opcode::SIMD_XTN:
        case Opcode::SIMD_SQXTN:
            os << "    simd_xtn(ctx.v[" << static_cast<int>(d.rd) << "], ctx.v[" << static_cast<int>(d.rn)
               << "], " << static_cast<unsigned>(d.elem_size) << "u, " << (d.q ? "true" : "false") << ", "
               << (d.op == Opcode::SIMD_SQXTN ? "true" : "false") << ");\n";
            break;

        // =====================================================================
        // Advanced SIMD Scalar (the 5 exact opcodes used in main)
        // =====================================================================
        case Opcode::SIMD_SCALAR_DUP: {
            const unsigned eb = 1u << d.elem_size;
            const char* ty = (eb == 1) ? "u8" : (eb == 2) ? "u16" : (eb == 4) ? "u32" : "u64";
            os << "    ctx.v[" << static_cast<int>(d.rd) << "].set_scalar_zero<" << ty << ">(ctx.v["
               << static_cast<int>(d.rn) << "].get<" << ty << ">(" << static_cast<unsigned>(d.elem_index) << "u));\n";
            break;
        }

        case Opcode::SIMD_SCALAR_SCVTF:
        case Opcode::SIMD_SCALAR_UCVTF: {
            const bool is_d = (d.elem_size == 3);
            const bool is_u = (d.op == Opcode::SIMD_SCALAR_UCVTF);
            if (is_d) {
                os << "    ctx.v[" << static_cast<int>(d.rd) << "].set_scalar_zero<double>(double(ctx.v["
                   << static_cast<int>(d.rn) << (is_u ? "].u64_at(0)));\n" : "].i64_at(0)));\n");
            } else {
                os << "    ctx.v[" << static_cast<int>(d.rd) << "].set_scalar_zero<float>(float(ctx.v["
                   << static_cast<int>(d.rn) << (is_u ? "].u32_at(0)));\n" : "].i32_at(0)));\n");
            }
            break;
        }

        case Opcode::SIMD_SCALAR_FADDP:
            if (d.elem_size == 3) {
                os << "    ctx.v[" << static_cast<int>(d.rd) << "].set_scalar_zero<double>(ctx.v["
                   << static_cast<int>(d.rn) << "].f64_at(0) + ctx.v[" << static_cast<int>(d.rn) << "].f64_at(1));\n";
            } else {
                os << "    ctx.v[" << static_cast<int>(d.rd) << "].set_scalar_zero<float>(ctx.v["
                   << static_cast<int>(d.rn) << "].f32_at(0) + ctx.v[" << static_cast<int>(d.rn) << "].f32_at(1));\n";
            }
            break;

        case Opcode::SIMD_SCALAR_FMUL_ELEM:
            if (d.elem_size == 3) {
                os << "    ctx.v[" << static_cast<int>(d.rd) << "].set_scalar_zero<double>(ctx.v["
                   << static_cast<int>(d.rn) << "].f64_at(0) * ctx.v[" << static_cast<int>(d.rm)
                   << "].f64_at(" << static_cast<unsigned>(d.elem_index) << "u));\n";
            } else {
                os << "    ctx.v[" << static_cast<int>(d.rd) << "].set_scalar_zero<float>(ctx.v["
                   << static_cast<int>(d.rn) << "].f32_at(0) * ctx.v[" << static_cast<int>(d.rm)
                   << "].f32_at(" << static_cast<unsigned>(d.elem_index) << "u));\n";
            }
            break;

        default:
            ++stats.insns_unsupported;
            ++stats.unsupported_mnemonics[d.mnemonic];
            os << "    // UNSUPPORTED: " << d.mnemonic << " raw=" << hex_u32(d.raw) << "\n";
            os << "    trap_udf(" << hex_u64(d.pc) << ", 0xDEADu);\n";
            return;
    }
    ++stats.insns_lifted;
}

}  // namespace

std::string sanitize_ident(const std::string& sym) {
    std::string out;
    out.reserve(sym.size());
    for (unsigned char ch : sym) {
        if (std::isalnum(ch) || ch == '_') out.push_back(static_cast<char>(ch));
        else out.push_back('_');
    }
    if (out.empty() || std::isdigit(static_cast<unsigned char>(out[0]))) {
        out.insert(out.begin(), '_');
    }
    return out;
}

void emit_function_cpp(const NsoModule& nso,
                       const analysis::ProgramAnalysis& prog,
                       const analysis::Function& fn,
                       const RecompOptions& opts,
                       std::ostream& os,
                       RecompStats& stats) {
    // 1. Decode all instructions in [fn.start, fn.end) and gather required local labels
    const usize n = static_cast<usize>((fn.end - fn.start) / 4);
    std::vector<DecodedInsn> insns;
    insns.reserve(n);

    std::unordered_set<u64> labels;
    std::unordered_map<u64, const analysis::JumpTable*> jt_map;
    for (const auto& jt : fn.jump_tables) {
        jt_map[jt.br_pc] = &jt;
        for (u64 tgt : jt.targets) {
            if (tgt >= fn.start && tgt < fn.end) labels.insert(tgt);
        }
    }

    for (usize i = 0; i < n; ++i) {
        const u64 pc = fn.start + i * 4;
        const u32 raw = read_le_unchecked<u32>(nso.image.data() + pc);
        const auto d = a64::decode_insn(raw, pc);
        if (d.is_branch_direct && d.branch_target >= fn.start && d.branch_target < fn.end) {
            labels.insert(d.branch_target);
        }
        insns.push_back(d);
    }

    // 2. Emit function signature + local NZCV flags. What the game writes never changes the registers, which are not in its memory,
    // nor where that memory is. The compiler cannot know it, and would read both again after each write.
    os << "void " << sub_ident(fn.start) << "(CpuContext& __restrict ctx) {\n";
    os << "    u8* const mem = g_mem_base;\n";
    os << "    bool fn = false, fz = false, fc = false, fv = false;\n";
    os << "    (void)fn; (void)fz; (void)fc; (void)fv; (void)ctx; (void)mem;\n";

    for (const auto& d : insns) {
        if (labels.count(d.pc)) {
            os << label_ident(d.pc) << ":\n";
        }
        if (opts.emit_pc_comments) {
            os << "    // 0x" << std::hex << d.pc << std::dec << ": " << a64::format_insn(d) << "\n";
        }
        const GamePatch* patch = find_game_patch(d.pc, d.raw);
        if (!patch || !patch->replaces) emit_insn(d, prog, fn, jt_map, os, stats);
        if (patch) {
            os << "    " << patch->code << "  // Change to the game\n";
            ++stats.game_patches;
        }
    }
    os << "}\n\n";
    ++stats.functions_emitted;
}

bool emit_recompiled_project(const NsoModule& nso,
                             const Mod0Info& mod0,
                             const analysis::ProgramAnalysis& prog,
                             const std::filesystem::path& out_dir,
                             const RecompOptions& opts,
                             RecompStats& stats,
                             std::string& error) {
    (void)mod0;
    std::error_code ec;
    std::filesystem::create_directories(out_dir, ec);
    if (ec) {
        error = "Failed to create output directory: " + ec.message();
        return false;
    }

    // Separate real code functions from PLT stubs
    std::vector<const analysis::Function*> code_funcs;
    code_funcs.reserve(prog.functions.size());
    for (const auto& fn : prog.functions) {
        if (fn.kind != analysis::FuncKind::PltStub) {
            code_funcs.push_back(&fn);
        }
    }

    // 1. Emit recomp_decls.hpp
    if (!opts.only_trampolines) {
        std::ofstream hdr(out_dir / "recomp_decls.hpp", std::ios::binary);
        if (!hdr) { error = "Failed to write recomp_decls.hpp"; return false; }
        hdr << "#pragma once\n#include \"runtime/cpu_context.hpp\"\n\n";
        hdr << "namespace b2::gen {\n\nusing b2::rt::CpuContext;\n\n";
        hdr << "// HLE PLT import trampolines (" << prog.plt_stubs.size() << ")\n";
        std::set<std::string> emitted_hle;
        for (const auto& plt : prog.plt_stubs) {
            const std::string id = sanitize_ident(plt.symbol_name);
            if (emitted_hle.insert(id).second) {
                hdr << "void hle_" << id << "(CpuContext& ctx);\n";
            }
        }
        hdr << "\n// Recompiled functions (" << code_funcs.size() << ")\n";
        for (const auto* fn : code_funcs) {
            hdr << "void " << sub_ident(fn->start) << "(CpuContext& ctx);\n";
        }
        hdr << "\n// Register all function table entries into b2::rt::dispatch\n";
        hdr << "void register_main_functions(b2::rt::u64 image_base);\n";
        hdr << "\n}  // namespace b2::gen\n";
    }

    // 2. Emit sharded .cpp files
    const u32 num_shards = std::max<u32>(1, std::min<u32>(opts.num_shards, static_cast<u32>(code_funcs.size())));
    const usize per_shard = (code_funcs.size() + num_shards - 1) / num_shards;

    std::vector<std::string> shard_filenames;
    shard_filenames.reserve(num_shards);

    if (!opts.only_trampolines) {
        for (u32 s = 0; s < num_shards; ++s) {
            const usize lo = s * per_shard;
            const usize hi = std::min(code_funcs.size(), lo + per_shard);
            if (lo >= hi) break;

            char fname[64];
            std::snprintf(fname, sizeof(fname), "recomp_shard_%03u.cpp", s);
            shard_filenames.emplace_back(fname);

            std::ofstream ofs(out_dir / fname, std::ios::binary);
            if (!ofs) { error = std::string("Failed to write ") + fname; return false; }
            ofs << "#include \"runtime/recomp_helpers.hpp\"\n";
            ofs << "#include \"recomp_decls.hpp\"\n\n";
            ofs << "namespace b2::gen {\nusing namespace b2::rt;\n\n";
            for (usize i = lo; i < hi; ++i) {
                emit_function_cpp(nso, prog, *code_funcs[i], opts, ofs, stats);
            }
            ofs << "}  // namespace b2::gen\n";
        }

        // 3. Emit recomp_fn_table.cpp
        {
            std::ofstream tbl(out_dir / "recomp_fn_table.cpp", std::ios::binary);
            if (!tbl) { error = "Failed to write recomp_fn_table.cpp"; return false; }
            tbl << "#include \"recomp_decls.hpp\"\n#include \"runtime/dispatch.hpp\"\n\n";
            tbl << "namespace b2::gen {\n\nstatic const b2::rt::FnTableEntry kMainFnTable[] = {\n";
            for (const auto* fn : code_funcs) {
                tbl << "    {" << hex_u64(fn->start) << ", &" << sub_ident(fn->start) << "},\n";
            }
            for (const auto& plt : prog.plt_stubs) {
                tbl << "    {" << hex_u64(plt.va) << ", &hle_" << sanitize_ident(plt.symbol_name) << "},\n";
            }
            tbl << "};\n\n";
            tbl << "void register_main_functions(b2::rt::u64 image_base) {\n";
            tbl << "    b2::rt::dispatch_init(image_base, " << hex_u64(nso.header.text.decompressed_size)
                << ", kMainFnTable, sizeof(kMainFnTable) / sizeof(kMainFnTable[0]));\n";
            tbl << "}\n\n}  // namespace b2::gen\n";
            stats.plt_thunks_emitted = prog.plt_stubs.size();
        }
    }

    // 4. Emit HLE PLT trampolines backed by b2::hle::find_import (no recompile of b2_game_code needed!)
    if (opts.emit_hle_stubs) {
        std::ofstream stubs(out_dir / "recomp_hle_trampolines.cpp", std::ios::binary);
        if (!stubs) { error = "Failed to write recomp_hle_trampolines.cpp"; return false; }
        stubs << "#include \"recomp_decls.hpp\"\n#include \"hle/hle_registry.hpp\"\n\n";
        stubs << "namespace b2::gen {\n\n";
        std::set<std::string> emitted_hle;
        for (const auto& plt : prog.plt_stubs) {
            const std::string id = sanitize_ident(plt.symbol_name);
            if (!emitted_hle.insert(id).second) continue;
            stubs << "void hle_" << id << "(CpuContext& ctx) {\n"
                  << "    static b2::hle::HleFn fn = b2::hle::find_import(\"" << plt.symbol_name << "\");\n"
                  << "    if (fn) { fn(ctx); return; }\n"
                  << "    b2::hle::unimplemented_import_trap(ctx, \"" << plt.symbol_name << "\");\n"
                  << "}\n";
        }
        stubs << "\n}  // namespace b2::gen\n";
        stats.plt_thunks_emitted = prog.plt_stubs.size();
    }

    // 5. Emit CMakeLists.txt for compiling the generated game library
    if (!opts.only_trampolines) {
        std::ofstream cm(out_dir / "CMakeLists.txt", std::ios::binary);
        if (!cm) { error = "Failed to write generated CMakeLists.txt"; return false; }
        cm << "add_library(b2_game_code STATIC\n";
        cm << "    recomp_fn_table.cpp\n";
        for (const auto& f : shard_filenames) {
            cm << "    " << f << "\n";
        }
        cm << ")\n";
        cm << "target_include_directories(b2_game_code PUBLIC \"${CMAKE_CURRENT_SOURCE_DIR}\")\n";
        cm << "target_link_libraries(b2_game_code PUBLIC b2_runtime)\n";
        cm << "if(NOT CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL \"MSVC\")\n";
        cm << "    target_compile_options(b2_game_code PRIVATE -O2 -mfma -ffp-contract=off -Wno-unused-label -Wno-unused-variable -Wno-unused-but-set-variable)\n";
        cm << "endif()\n";
    }

    return true;
}

}  // namespace b2::recomp
