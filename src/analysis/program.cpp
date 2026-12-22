#include "analysis/program.hpp"

#include "aarch64/decode.hpp"

#include <algorithm>
#include <cstdio>
#include <limits>
#include <unordered_map>

namespace b2::analysis {

namespace {

using a64::AddrMode;
using a64::Cond;
using a64::DecodedInsn;
using a64::Opcode;

std::string make_sub_name(u64 va) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "sub_%llx", static_cast<unsigned long long>(va));
    return buf;
}

bool read_table_entry(std::span<const u8> img,
                      u64 table_va,
                      u32 idx,
                      u8 entry_bytes,
                      bool entry_signed,
                      i64& out_val) {
    const u64 addr = table_va + static_cast<u64>(idx) * entry_bytes;
    if (addr + entry_bytes > img.size()) {
        return false;
    }
    switch (entry_bytes) {
        case 1:
            if (entry_signed) {
                i8 v = 0;
                read_le(img, static_cast<usize>(addr), v);
                out_val = v;
            } else {
                u8 v = 0;
                read_le(img, static_cast<usize>(addr), v);
                out_val = v;
            }
            return true;
        case 2:
            if (entry_signed) {
                i16 v = 0;
                read_le(img, static_cast<usize>(addr), v);
                out_val = v;
            } else {
                u16 v = 0;
                read_le(img, static_cast<usize>(addr), v);
                out_val = v;
            }
            return true;
        case 4:
            if (entry_signed) {
                i32 v = 0;
                read_le(img, static_cast<usize>(addr), v);
                out_val = v;
            } else {
                u32 v = 0;
                read_le(img, static_cast<usize>(addr), v);
                out_val = v;
            }
            return true;
        default:
            return false;
    }
}

bool in_rodata_or_data(const NsoModule& nso, u64 va) {
    const u64 ro_lo = nso.header.rodata.memory_offset;
    const u64 ro_hi = ro_lo + nso.header.rodata.decompressed_size;
    if (va >= ro_lo && va < ro_hi) return true;
    const u64 da_lo = nso.header.data.memory_offset;
    const u64 da_hi = da_lo + nso.header.data.decompressed_size;
    if (va >= da_lo && va < da_hi) return true;
    return false;
}

bool is_mov_reg(const DecodedInsn& d, u8& dst, u8& src) {
    if (d.op == Opcode::ORR_REG && d.rn == 31 && d.shift_amt == 0) {
        dst = d.rd;
        src = d.rm;
        return true;
    }
    if (d.op == Opcode::ADD_IMM && d.uimm == 0 && d.rn != 31 && d.rd != 31) {
        dst = d.rd;
        src = d.rn;
        return true;
    }
    return false;
}

// Check if instruction writes GPR `reg` (ignoring writes to xzr/sp when reg < 31).
bool writes_gpr(const DecodedInsn& d, u8 reg) {
    if (reg >= 31) return false;
    switch (d.op) {
        case Opcode::ADR:
        case Opcode::ADRP:
        case Opcode::ADD_IMM:
        case Opcode::ADDS_IMM:
        case Opcode::SUB_IMM:
        case Opcode::SUBS_IMM:
        case Opcode::AND_IMM:
        case Opcode::ORR_IMM:
        case Opcode::EOR_IMM:
        case Opcode::ANDS_IMM:
        case Opcode::MOVN:
        case Opcode::MOVZ:
        case Opcode::MOVK:
        case Opcode::SBFM:
        case Opcode::BFM:
        case Opcode::UBFM:
        case Opcode::EXTR:
        case Opcode::LDR_LIT:
        case Opcode::LDRSW_LIT:
        case Opcode::LDRB:
        case Opcode::LDRH:
        case Opcode::LDR:
        case Opcode::LDRSB:
        case Opcode::LDRSH:
        case Opcode::LDRSW:
        case Opcode::LDXR:
        case Opcode::LDAXR:
        case Opcode::LDAR:
        case Opcode::LDLAR:
        case Opcode::UDIV:
        case Opcode::SDIV:
        case Opcode::LSLV:
        case Opcode::LSRV:
        case Opcode::ASRV:
        case Opcode::RORV:
        case Opcode::CRC32:
        case Opcode::RBIT:
        case Opcode::REV16:
        case Opcode::REV32:
        case Opcode::REV:
        case Opcode::CLZ:
        case Opcode::CLS:
        case Opcode::AND_REG:
        case Opcode::BIC_REG:
        case Opcode::ORR_REG:
        case Opcode::ORN_REG:
        case Opcode::EOR_REG:
        case Opcode::EON_REG:
        case Opcode::ANDS_REG:
        case Opcode::BICS_REG:
        case Opcode::ADD_SHIFT:
        case Opcode::ADDS_SHIFT:
        case Opcode::SUB_SHIFT:
        case Opcode::SUBS_SHIFT:
        case Opcode::ADD_EXT:
        case Opcode::ADDS_EXT:
        case Opcode::SUB_EXT:
        case Opcode::SUBS_EXT:
        case Opcode::ADC:
        case Opcode::ADCS:
        case Opcode::SBC:
        case Opcode::SBCS:
        case Opcode::CSEL:
        case Opcode::CSINC:
        case Opcode::CSINV:
        case Opcode::CSNEG:
        case Opcode::MADD:
        case Opcode::MSUB:
        case Opcode::SMADDL:
        case Opcode::SMSUBL:
        case Opcode::SMULH:
        case Opcode::UMADDL:
        case Opcode::UMSUBL:
        case Opcode::UMULH:
        case Opcode::FMOV_FP_TO_GPR:
        case Opcode::FCVTNS:
        case Opcode::FCVTPS:
        case Opcode::FCVTMS:
        case Opcode::FCVTZS:
        case Opcode::FCVTAS:
        case Opcode::FCVTNU:
        case Opcode::FCVTPU:
        case Opcode::FCVTMU:
        case Opcode::FCVTZU:
        case Opcode::FCVTAU:
        case Opcode::FCVTZS_FIXED:
        case Opcode::FCVTZU_FIXED:
        case Opcode::SIMD_SMOV:
        case Opcode::SIMD_UMOV:
        case Opcode::MRS:
            return d.rd == reg;
        case Opcode::LDP:
        case Opcode::LDPSW:
        case Opcode::LDNP:
            return d.rd == reg || d.ra == reg;
        case Opcode::LDXP:
        case Opcode::LDAXP:
            return d.rd == reg || d.rm == reg;
        case Opcode::STXR:
        case Opcode::STLXR:
        case Opcode::STXP:
        case Opcode::STLXP:
            return d.ra == reg;
        default:
            return false;
    }
}

// Resolve a constant address in `reg` by tracing backward inside decoded function instructions.
// Handles ADRP+ADD, ADR, MOV chains, hoisted bases, and stack-spill reload/store chains ([sp, #off]).
bool resolve_const_addr_backward(const std::vector<DecodedInsn>& insns,
                                 usize from_idx,
                                 u8 reg,
                                 u64& out_addr,
                                 int depth = 0) {
    if (reg >= 31 || depth > 12) return false;
    i64 acc_offset = 0;

    for (usize k = from_idx; k-- > 0;) {
        const auto& d = insns[k];
        if (!writes_gpr(d, reg)) continue;

        if (d.op == Opcode::ADR || d.op == Opcode::ADRP) {
            out_addr = static_cast<u64>(static_cast<i64>(d.uimm) + acc_offset);
            return true;
        }
        if (d.op == Opcode::ADD_IMM && d.rn != 31) {
            acc_offset += static_cast<i64>(d.uimm);
            reg = d.rn;
            continue;
        }
        if (d.op == Opcode::SUB_IMM && d.rn != 31) {
            acc_offset -= static_cast<i64>(d.uimm);
            reg = d.rn;
            continue;
        }
        u8 m_dst = 31, m_src = 31;
        if (is_mov_reg(d, m_dst, m_src) && m_dst == reg) {
            reg = m_src;
            continue;
        }
        // Stack spill reload: LDR xReg, [sp, #off] or LDP ... [sp, #off]
        if ((d.op == Opcode::LDR || d.op == Opcode::LDP) && d.sf && d.rn == 31 && d.addr_mode == AddrMode::Offset) {
            const i64 slot_off = (d.op == Opcode::LDP && d.ra == reg) ? (d.imm + 8) : d.imm;
            for (usize s = k; s-- > 0;) {
                const auto& st = insns[s];
                if (st.op == Opcode::STR && st.sf && st.rn == 31 && st.addr_mode == AddrMode::Offset && st.imm == slot_off) {
                    u64 spilled_val = 0;
                    if (resolve_const_addr_backward(insns, s, st.rd, spilled_val, depth + 1)) {
                        out_addr = static_cast<u64>(static_cast<i64>(spilled_val) + acc_offset);
                        return true;
                    }
                    break;
                }
                if (st.op == Opcode::STP && st.sf && st.rn == 31 && st.addr_mode == AddrMode::Offset) {
                    if (st.imm == slot_off || st.imm + 8 == slot_off) {
                        const u8 src_r = (st.imm == slot_off) ? st.rd : st.ra;
                        u64 spilled_val = 0;
                        if (resolve_const_addr_backward(insns, s, src_r, spilled_val, depth + 1)) {
                            out_addr = static_cast<u64>(static_cast<i64>(spilled_val) + acc_offset);
                            return true;
                        }
                        break;
                    }
                }
            }
            // Keep scanning earlier in function in case a sibling branch also reloaded this reg
            continue;
        }
        // If overwritten by a non-const instruction in a sibling CFG branch before our basic block,
        // fallback: check if the same register was initialized by ADRP+ADD in the function prologue!
        // (Only safe for callee-saved / hoisted table base registers, verified downstream against .rodata & fn range!)
        if (depth == 0) {
            const usize prologue_end = std::min<usize>(insns.size(), 256);
            if (k >= prologue_end) {
                // Continue scanning earlier ONLY for hoisted ADRP+ADD into `reg`
                continue;
            }
        }
        return false;
    }
    return false;
}

// True if `copy` was set by `mov copy, src` before `idx` and both registers still hold that value there.
bool is_live_copy(const std::vector<DecodedInsn>& insns, usize idx, usize min_idx, u8 copy, u8 src) {
    for (usize k = idx; k-- > min_idx;) {
        u8 m_dst = 31, m_src = 31;
        if (is_mov_reg(insns[k], m_dst, m_src) && m_dst == copy) return m_src == src;
        if (writes_gpr(insns[k], copy) || writes_gpr(insns[k], src)) return false;
    }
    return false;
}

// Search backward near `from_idx` for a switch bounds check on `idx_reg`:
//   CMP/SUBS xzr/wzr, idx_reg, #max_val ; B.HI/B.HS/B.LS default_pc
// Or bitmask clamp:
//   AND idx_reg, ..., #pow2_mask
bool find_switch_bound(const std::vector<DecodedInsn>& insns,
                       usize from_idx,
                       u8 idx_reg,
                       u64 br_pc,
                       u32& out_count,
                       u64& out_default_pc) {
    // Allow tracing through a simple UBFM/UXTW/MOV of idx_reg
    u8 cur_reg = idx_reg;
    const usize min_scan = (from_idx > 40) ? (from_idx - 40) : 0;

    // First look for a conditional branch guarding the jump table (jumping over br_pc, or jumping into the table)
    for (usize k = from_idx; k-- > min_scan;) {
        const auto& br = insns[k];
        if (br.op == Opcode::B_COND) {
            // Only a forward branch that lands at or before the BR reaches the table; a default block may
            // also sit just before the check.
            const bool skips_br = (br.branch_target > br_pc || br.branch_target <= br.pc);
            const bool is_hi_hs = (br.cond == Cond::HI || br.cond == Cond::CS);
            const bool is_ls_lo = (br.cond == Cond::LS || br.cond == Cond::CC);

            if ((skips_br && is_hi_hs) || (!skips_br && is_ls_lo)) {
                // Find the flag-setting CMP (SUBS imm) right before `br`
                const usize cmp_min = (k > 8) ? (k - 8) : 0;
                for (usize j = k; j-- > cmp_min;) {
                    const auto& c = insns[j];
                    if (c.set_flags) {
                        // The compiler may test the original register after copying it: mov w10, w9 ; cmp w9, #4
                        if (c.op == Opcode::SUBS_IMM && c.rd == 31 &&
                            (c.rn == cur_reg || is_live_copy(insns, j, min_scan, cur_reg, c.rn))) {
                            const u64 max_val = c.uimm;
                            if (max_val < 65536) {
                                if (br.cond == Cond::HI || br.cond == Cond::LS) {
                                    out_count = static_cast<u32>(max_val + 1);
                                } else {
                                    out_count = static_cast<u32>(max_val);
                                }
                                out_default_pc = skips_br ? br.branch_target : (br.pc + 4);
                                return out_count > 0;
                            }
                        }
                        break;  // Hit another flag setter
                    }
                }
            }
        }
        // Track zero-extension / register move of cur_reg if it occurred between CMP and LDRSW
        u8 m_dst = 31, m_src = 31;
        if (is_mov_reg(br, m_dst, m_src) && m_dst == cur_reg) {
            cur_reg = m_src;
            continue;
        }
        if (br.op == Opcode::UBFM && br.rd == cur_reg && br.immr == 0 && (br.imms == 31 || br.imms == 15 || br.imms == 7)) {
            cur_reg = br.rn;
            continue;
        }
        if (br.op == Opcode::AND_IMM && br.rd == cur_reg && br.uimm == 0xFFFFFFFFULL) {  // 32 -> 64-bit zero-extension
            cur_reg = br.rn;
            continue;
        }
        if (br.op == Opcode::AND_IMM && br.rd == cur_reg) {
            // Bitmask clamp e.g. AND w8, w8, #0xF -> max 16 cases
            if (br.uimm > 0 && br.uimm < 4096 && ((br.uimm + 1) & br.uimm) == 0) {
                out_count = static_cast<u32>(br.uimm + 1);
                out_default_pc = 0;
                return true;
            }
        }
        // An earlier check says nothing about a value computed after it.
        if (writes_gpr(br, cur_reg)) return false;
    }
    return false;
}

enum class BrClassification {
    JumpTable,
    IndirectTailCall,
    Unresolved,
};

BrClassification analyze_br_in_function(const NsoModule& nso,
                                        const Function& fn,
                                        const std::vector<DecodedInsn>& insns,
                                        usize br_idx,
                                        JumpTable& out_jt) {
    const auto& br = insns[br_idx];
    const u8 target_reg = br.rn;
    if (target_reg >= 31) return BrClassification::Unresolved;

    // Step 1: Walk backward to find the definition of `target_reg` (skipping interleaved unrelated insns).
    usize def_idx = std::numeric_limits<usize>::max();
    u8 cur_target_reg = target_reg;
    bool saw_epilogue_restore = false;

    const usize min_def = (br_idx > 24) ? (br_idx - 24) : 0;
    for (usize k = br_idx; k-- > min_def;) {
        const auto& d = insns[k];
        if ((d.op == Opcode::LDP || d.op == Opcode::LDR) && d.rn == 31 &&
            (d.addr_mode == AddrMode::PostIndex || d.rd == 29 || d.ra == 30)) {
            saw_epilogue_restore = true;
        }
        if (!writes_gpr(d, cur_target_reg)) continue;

        u8 m_dst = 31, m_src = 31;
        if (is_mov_reg(d, m_dst, m_src) && m_dst == cur_target_reg) {
            cur_target_reg = m_src;
            continue;
        }
        def_idx = k;
        break;
    }

    // If `target_reg` wasn't defined in the last 24 instructions (e.g. function arg or callee-saved reg)
    // and we saw an epilogue restore (or it's x0..x17 arg/temp), treat as indirect tail call.
    if (def_idx == std::numeric_limits<usize>::max()) {
        if (saw_epilogue_restore || cur_target_reg <= 17) {
            return BrClassification::IndirectTailCall;
        }
        return BrClassification::Unresolved;
    }

    const auto& def = insns[def_idx];

    // Step 2: Check Jump Table idiom:
    //   ADD xDst, xA, xB{, LSL/SXTW/SXTH/SXTB #shift}
    if (def.op == Opcode::ADD_SHIFT || def.op == Opcode::ADD_EXT) {
        const u8 opA = def.rn;
        const u8 opB = def.rm;

        // Find which operand came from a RegOffset table load (LDRSW / LDRSH / LDRSB / LDRH / LDRB / LDR)
        auto find_table_load = [&](u8 reg, usize& out_load_idx) -> bool {
            const usize min_ld = (def_idx > 20) ? (def_idx - 20) : 0;
            for (usize k = def_idx; k-- > min_ld;) {
                const auto& ld = insns[k];
                if (!writes_gpr(ld, reg)) continue;
                if ((ld.op == Opcode::LDRSW || ld.op == Opcode::LDRSH || ld.op == Opcode::LDRSB ||
                     ld.op == Opcode::LDRH || ld.op == Opcode::LDRB || ld.op == Opcode::LDR) &&
                    ld.addr_mode == AddrMode::RegOffset) {
                    out_load_idx = k;
                    return true;
                }
                return false;
            }
            return false;
        };

        usize load_idx = 0;
        u8 base_reg = 31;
        u8 scale_shift = 0;
        bool matched_load = false;

        if (find_table_load(opA, load_idx)) {
            base_reg = opB;
            scale_shift = 0;
            matched_load = true;
        } else if (find_table_load(opB, load_idx)) {
            base_reg = opA;
            scale_shift = def.shift_amt;
            matched_load = true;
        }

        if (matched_load) {
            const auto& ld = insns[load_idx];
            u64 table_va = 0;
            u64 base_va = 0;

            const bool got_table = resolve_const_addr_backward(insns, load_idx, ld.rn, table_va);
            bool got_base = false;
            if (base_reg == ld.rn && got_table) {
                base_va = table_va;
                got_base = true;
            } else {
                got_base = resolve_const_addr_backward(insns, def_idx, base_reg, base_va);
            }

            if (got_table && got_base && in_rodata_or_data(nso, table_va)) {
                u8 entry_bytes = ld.access_bytes;
                bool entry_signed = (ld.op == Opcode::LDRSW || ld.op == Opcode::LDRSH || ld.op == Opcode::LDRSB);

                u32 count = 0;
                u64 default_pc = 0;
                const bool has_bounds = find_switch_bound(insns, load_idx, ld.rm, br.pc, count, default_pc);

                JumpTable jt{};
                jt.br_pc = br.pc;
                jt.table_va = table_va;
                jt.base_va = base_va;
                jt.index_reg = ld.rm;
                jt.target_reg = target_reg;
                jt.entry_bytes = entry_bytes;
                jt.entry_signed = entry_signed;
                jt.scale_shift = scale_shift;
                jt.default_pc = default_pc;
                jt.from_bounds_check = has_bounds;

                if (has_bounds && count > 0) {
                    bool all_valid = true;
                    jt.targets.reserve(count);
                    for (u32 i = 0; i < count; ++i) {
                        i64 off = 0;
                        if (!read_table_entry(nso.image, table_va, i, entry_bytes, entry_signed, off)) {
                            all_valid = false;
                            break;
                        }
                        const u64 target = static_cast<u64>(static_cast<i64>(base_va) + (off << scale_shift));
                        if (target < fn.start || target >= fn.end || (target & 3u) != 0) {
                            all_valid = false;
                            break;
                        }
                        jt.targets.push_back(target);
                    }
                    if (all_valid) {
                        jt.count = count;
                        out_jt = std::move(jt);
                        return BrClassification::JumpTable;
                    }
                }

                // Fallback: infer table length by scanning valid intra-function targets sequentially
                jt.targets.clear();
                jt.from_bounds_check = false;
                for (u32 i = 0; i < 4096; ++i) {
                    i64 off = 0;
                    if (!read_table_entry(nso.image, table_va, i, entry_bytes, entry_signed, off)) break;
                    const u64 target = static_cast<u64>(static_cast<i64>(base_va) + (off << scale_shift));
                    if (target < fn.start || target >= fn.end || (target & 3u) != 0) break;
                    jt.targets.push_back(target);
                }
                if (jt.targets.size() >= 2) {
                    jt.count = static_cast<u32>(jt.targets.size());
                    out_jt = std::move(jt);
                    return BrClassification::JumpTable;
                }
            }
            // Matched LDRSW+ADD jump-table structure, never misclassify as tail call!
            return BrClassification::Unresolved;
        }
    }

    // Step 3: Check indirect tail call patterns:
    //   - Loaded from vtable / struct / global pointer (LDR xDst, [xObj, #off] or LDR xDst, [xBase, xIdx])
    //   - Computed by CSEL / ADR / ADRP+ADD / BLR result / epilogue restore
    if (def.op == Opcode::LDR || def.op == Opcode::LDP || def.op == Opcode::LDR_LIT ||
        def.op == Opcode::CSEL || def.op == Opcode::ADD_IMM || def.op == Opcode::ADR ||
        def.op == Opcode::ADRP || saw_epilogue_restore) {
        return BrClassification::IndirectTailCall;
    }

    return BrClassification::Unresolved;
}

}  // namespace

ProgramAnalysis analyze_program(const NsoModule& nso, const Mod0Info& mod0, const EhFrameInfo& eh) {
    ProgramAnalysis out{};
    const auto text = nso.text_span();
    const u64 text_base = nso.header.text.memory_offset;
    const u64 text_end = text_base + text.size();

    // -------------------------------------------------------------------------
    // 1. Resolve all PLT stubs via .rela.plt (R_AARCH64_JUMP_SLOT -> GOT VA)
    // -------------------------------------------------------------------------
    std::unordered_map<u64, u32> got_va_to_sym;
    got_va_to_sym.reserve(mod0.rela_plt.size() * 2);
    for (const auto& r : mod0.rela_plt) {
        if (r.type == 1026u) {  // R_AARCH64_JUMP_SLOT
            got_va_to_sym[r.offset] = r.sym_index;
            ++out.stats.plt_relocs_total;
        }
    }

    const usize insn_count = text.size() / 4;
    for (usize i = 0; i + 3 < insn_count; ++i) {
        const u64 pc = text_base + i * 4;
        const auto d0 = a64::decode_insn(read_le_unchecked<u32>(text.data() + i * 4), pc);
        if (d0.op != Opcode::ADRP || d0.rd != 16) continue;

        const auto d1 = a64::decode_insn(read_le_unchecked<u32>(text.data() + (i + 1) * 4), pc + 4);
        if (d1.op != Opcode::LDR || !d1.sf || d1.rd != 17 || d1.rn != 16 || d1.addr_mode != AddrMode::Offset) continue;

        const auto d2 = a64::decode_insn(read_le_unchecked<u32>(text.data() + (i + 2) * 4), pc + 8);
        if (d2.op != Opcode::ADD_IMM || !d2.sf || d2.rd != 16 || d2.rn != 16) continue;

        const auto d3 = a64::decode_insn(read_le_unchecked<u32>(text.data() + (i + 3) * 4), pc + 12);
        if (d3.op != Opcode::BR || d3.rn != 17) continue;

        const u64 got_va = d0.uimm + static_cast<u64>(d1.imm);
        auto it = got_va_to_sym.find(got_va);
        if (it != got_va_to_sym.end()) {
            PltStub stub{};
            stub.va = pc;
            stub.size = 16;
            stub.got_va = got_va;
            stub.sym_index = it->second;
            if (stub.sym_index < mod0.symbols.size()) {
                stub.symbol_name = mod0.symbols[stub.sym_index].name;
            }
            out.plt_by_va[stub.va] = out.plt_stubs.size();
            out.plt_stubs.push_back(std::move(stub));
            i += 3;
        }
    }
    out.stats.plt_stubs_resolved = out.plt_stubs.size();

    // -------------------------------------------------------------------------
    // 2. Collect export names, .init_array, .rela.dyn text targets, and BL targets
    // -------------------------------------------------------------------------
    std::unordered_map<u64, std::string> export_names;
    for (const auto& sym : mod0.symbols) {
        if (sym.is_export() && sym.value >= text_base && sym.value < text_end) {
            if (!export_names.count(sym.value)) {
                export_names[sym.value] = sym.name;
            }
        }
    }

    for (const auto& r : mod0.rela_dyn) {
        if (r.type == 1027u) {  // R_AARCH64_RELATIVE
            const u64 target = static_cast<u64>(r.addend);
            if (target >= text_base && target < text_end && (target & 3u) == 0) {
                out.reloc_text_targets.insert(target);
            }
        }
    }

    std::unordered_set<u64> bl_targets;
    bl_targets.reserve(32768);
    auto is_mod0_data = [&](u64 pc) -> bool {
        if (!mod0.found) return false;
        if (pc == text_base + 4) return true;
        return pc >= mod0.mod0_va && pc < (mod0.mod0_va + 0x1C);
    };
    for (usize i = 0; i < insn_count; ++i) {
        const u64 pc = text_base + i * 4;
        if (is_mod0_data(pc)) continue;
        const u32 raw = read_le_unchecked<u32>(text.data() + i * 4);
        if (raw == 0) continue;
        const auto d = a64::decode_insn(raw, pc);
        if (d.is_call_direct && d.branch_target >= text_base && d.branch_target < text_end) {
            bl_targets.insert(d.branch_target);
        }
    }
    out.stats.bl_targets_total = bl_targets.size();

    // -------------------------------------------------------------------------
    // 3. Assemble complete function table
    // -------------------------------------------------------------------------
    // 3a. Start with all .eh_frame FDEs
    std::unordered_set<u64> known_starts;
    known_starts.reserve(eh.functions.size() * 2 + 1024);

    for (const auto& fde : eh.functions) {
        if (fde.start < text_base || fde.end > text_end || fde.end <= fde.start) continue;
        if (known_starts.count(fde.start)) continue;
        Function fn{};
        fn.start = fde.start;
        fn.end = fde.end;
        fn.kind = FuncKind::EhFrame;
        auto eit = export_names.find(fn.start);
        fn.name = (eit != export_names.end()) ? eit->second : make_sub_name(fn.start);
        known_starts.insert(fn.start);
        out.functions.push_back(std::move(fn));
        ++out.stats.eh_frame_functions;
    }

    // 3b. Add all resolved PLT stubs
    for (const auto& plt : out.plt_stubs) {
        if (known_starts.count(plt.va)) continue;
        Function fn{};
        fn.start = plt.va;
        fn.end = plt.va + plt.size;
        fn.kind = FuncKind::PltStub;
        fn.name = "plt__" + plt.symbol_name;
        known_starts.insert(fn.start);
        out.functions.push_back(std::move(fn));
    }

    // Sort current functions by start to check containment and find gaps for extra discoveries
    auto sort_funcs = [&]() {
        std::sort(out.functions.begin(), out.functions.end(), [](const Function& a, const Function& b) {
            return a.start < b.start;
        });
    };
    sort_funcs();

    auto is_inside_any_func = [&](u64 va) -> bool {
        auto it = std::upper_bound(out.functions.begin(), out.functions.end(), va,
                                   [](u64 v, const Function& f) { return v < f.start; });
        if (it == out.functions.begin()) return false;
        --it;
        return va >= it->start && va < it->end;
    };

    auto next_func_start_after = [&](u64 va) -> u64 {
        auto it = std::upper_bound(out.functions.begin(), out.functions.end(), va,
                                   [](u64 v, const Function& f) { return v < f.start; });
        if (it != out.functions.end()) return it->start;
        return text_end;
    };

    // 3c. Add any exports / .init_array entries not covered by FDEs
    std::vector<u64> extra_seeds;
    for (const auto& [va, _] : export_names) {
        if (!known_starts.count(va) && !is_inside_any_func(va)) {
            extra_seeds.push_back(va);
        }
    }
    for (u64 va : mod0.init_array) {
        if (va >= text_base && va < text_end && !known_starts.count(va) && !is_inside_any_func(va)) {
            extra_seeds.push_back(va);
        }
    }
    std::sort(extra_seeds.begin(), extra_seeds.end());
    extra_seeds.erase(std::unique(extra_seeds.begin(), extra_seeds.end()), extra_seeds.end());
    for (usize i = 0; i < extra_seeds.size(); ++i) {
        const u64 va = extra_seeds[i];
        u64 end_va = next_func_start_after(va);
        if (i + 1 < extra_seeds.size() && extra_seeds[i + 1] < end_va) {
            end_va = extra_seeds[i + 1];
        }
        Function fn{};
        fn.start = va;
        fn.end = end_va;
        fn.kind = FuncKind::ExportOrInit;
        auto eit = export_names.find(va);
        fn.name = (eit != export_names.end()) ? eit->second : make_sub_name(va);
        known_starts.insert(va);
        out.functions.push_back(std::move(fn));
        ++out.stats.extra_export_init_functions;
    }
    sort_funcs();

    // 3d. Classify all BL targets & add any outside existing functions
    std::vector<u64> extra_bl_starts;
    for (u64 tgt : bl_targets) {
        if (out.plt_by_va.count(tgt)) {
            ++out.stats.bl_targets_plt;
        } else if (known_starts.count(tgt)) {
            ++out.stats.bl_targets_resolved_func;
        } else if (is_inside_any_func(tgt)) {
            ++out.stats.bl_targets_mid_func;
            if (out.sample_mid_func_bl_targets.size() < 20) {
                out.sample_mid_func_bl_targets.push_back(tgt);
            }
        } else {
            extra_bl_starts.push_back(tgt);
        }
    }
    std::sort(extra_bl_starts.begin(), extra_bl_starts.end());
    extra_bl_starts.erase(std::unique(extra_bl_starts.begin(), extra_bl_starts.end()), extra_bl_starts.end());
    for (usize i = 0; i < extra_bl_starts.size(); ++i) {
        const u64 va = extra_bl_starts[i];
        u64 end_va = next_func_start_after(va);
        if (i + 1 < extra_bl_starts.size() && extra_bl_starts[i + 1] < end_va) {
            end_va = extra_bl_starts[i + 1];
        }
        Function fn{};
        fn.start = va;
        fn.end = end_va;
        fn.kind = FuncKind::DiscoveredBl;
        fn.name = make_sub_name(va);
        known_starts.insert(va);
        out.functions.push_back(std::move(fn));
        ++out.stats.extra_bl_functions;
        ++out.stats.bl_targets_resolved_func;
    }
    sort_funcs();

    // 3e. Check .rela.dyn text pointers outside any known function (excluding NSO header/MOD0 data)
    const u64 mod0_end_va = mod0.found ? (mod0.mod0_va + 0x1C) : (text_base + 4);
    std::vector<u64> extra_reloc_starts;
    for (u64 tgt : out.reloc_text_targets) {
        if (tgt < mod0_end_va) continue;
        if (!known_starts.count(tgt) && !is_inside_any_func(tgt)) {
            extra_reloc_starts.push_back(tgt);
        }
    }
    std::sort(extra_reloc_starts.begin(), extra_reloc_starts.end());
    for (usize i = 0; i < extra_reloc_starts.size(); ++i) {
        const u64 va = extra_reloc_starts[i];
        u64 end_va = next_func_start_after(va);
        if (i + 1 < extra_reloc_starts.size() && extra_reloc_starts[i + 1] < end_va) {
            end_va = extra_reloc_starts[i + 1];
        }
        Function fn{};
        fn.start = va;
        fn.end = end_va;
        fn.kind = FuncKind::DiscoveredReloc;
        fn.name = make_sub_name(va);
        known_starts.insert(va);
        out.functions.push_back(std::move(fn));
        ++out.stats.extra_reloc_functions;
    }
    sort_funcs();

    out.stats.total_functions = out.functions.size();
    out.func_by_start.reserve(out.functions.size() * 2);
    for (usize i = 0; i < out.functions.size(); ++i) {
        out.func_by_start[out.functions[i].start] = i;
    }

    // -------------------------------------------------------------------------
    // 4. Per-function analysis: Jump Tables, Indirect Tail Calls, LL/SC Exclusives
    // -------------------------------------------------------------------------
    std::vector<DecodedInsn> fn_insns;
    for (auto& fn : out.functions) {
        if (fn.kind == FuncKind::PltStub) {
            ++out.stats.br_total;
            ++out.stats.br_plt;
            continue;
        }

        const usize n = static_cast<usize>((fn.end - fn.start) / 4);
        fn_insns.clear();
        fn_insns.reserve(n);
        for (usize i = 0; i < n; ++i) {
            const u64 pc = fn.start + i * 4;
            const u32 raw = read_le_unchecked<u32>(nso.image.data() + pc);
            fn_insns.push_back(a64::decode_insn(raw, pc));
        }

        for (usize i = 0; i < fn_insns.size(); ++i) {
            const auto& d = fn_insns[i];
            if (d.is_branch_direct) {
                const u64 tgt = d.branch_target;
                if (tgt >= fn.start && tgt < fn.end) {
                    ++out.stats.direct_branch_intra_func;
                } else if (out.plt_by_va.count(tgt)) {
                    ++out.stats.direct_branch_tail_to_plt;
                } else if (out.func_by_start.count(tgt)) {
                    ++out.stats.direct_branch_tail_to_func;
                } else if (tgt >= text_base && tgt < text_end) {
                    ++out.stats.direct_branch_cross_mid_func;
                } else {
                    ++out.stats.direct_branch_outside_text;
                }
            } else if (d.op == Opcode::BR) {
                ++out.stats.br_total;
                JumpTable jt{};
                const auto cls = analyze_br_in_function(nso, fn, fn_insns, i, jt);
                if (cls == BrClassification::JumpTable) {
                    ++out.stats.br_jump_tables;
                    if (jt.from_bounds_check) ++out.stats.br_jump_tables_with_bounds;
                    else ++out.stats.br_jump_tables_inferred_len;
                    out.stats.jump_table_total_cases += jt.targets.size();
                    fn.jump_tables.push_back(std::move(jt));
                } else if (cls == BrClassification::IndirectTailCall) {
                    ++out.stats.br_indirect_tail_calls;
                    fn.indirect_tail_brs.push_back(d.pc);
                } else {
                    ++out.stats.br_unresolved;
                    fn.unresolved_brs.push_back(d.pc);
                    if (out.sample_unresolved_brs.size() < 20) {
                        out.sample_unresolved_brs.push_back(d.pc);
                    }
                }
            } else if (d.op == Opcode::LDXR || d.op == Opcode::LDAXR ||
                       d.op == Opcode::LDXP || d.op == Opcode::LDAXP) {
                ++out.stats.exclusive_loads;
                // Check if paired with a matching STXR/STLXR within ~16 instructions
                bool found_pair = false;
                const usize lim = std::min(fn_insns.size(), i + 20);
                for (usize j = i + 1; j < lim; ++j) {
                    const auto opj = fn_insns[j].op;
                    if (opj == Opcode::STXR || opj == Opcode::STLXR ||
                        opj == Opcode::STXP || opj == Opcode::STLXP) {
                        found_pair = true;
                        break;
                    }
                    if (fn_insns[j].is_call_direct || fn_insns[j].is_call_indirect || fn_insns[j].is_ret) {
                        break;
                    }
                }
                if (found_pair) ++out.stats.exclusive_simple_loops;
                else ++out.stats.exclusive_complex;
            } else if (d.op == Opcode::STXR || d.op == Opcode::STLXR ||
                       d.op == Opcode::STXP || d.op == Opcode::STLXP) {
                ++out.stats.exclusive_stores;
            }
        }
    }

    return out;
}

}  // namespace b2::analysis
