#pragma once

#include "aarch64/insn.hpp"
#include "common/types.hpp"
#include "loader/eh_frame.hpp"
#include "loader/mod0.hpp"
#include "loader/nso.hpp"

#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace b2::analysis {

struct PltStub {
    u64 va = 0;
    u64 size = 16;
    u64 got_va = 0;
    u32 sym_index = 0;
    std::string symbol_name;
};

struct JumpTable {
    u64 br_pc = 0;
    u64 table_va = 0;
    u64 base_va = 0;
    u8 index_reg = 31;
    u8 target_reg = 31;
    u8 entry_bytes = 4;
    bool entry_signed = true;
    u8 scale_shift = 0;
    u32 count = 0;
    u64 default_pc = 0;
    bool from_bounds_check = false;
    std::vector<u64> targets;
};

enum class FuncKind : u8 {
    EhFrame,
    PltStub,
    ExportOrInit,
    DiscoveredBl,
    DiscoveredReloc,
};

struct Function {
    u64 start = 0;
    u64 end = 0;
    FuncKind kind = FuncKind::EhFrame;
    std::string name;
    std::vector<JumpTable> jump_tables;
    std::vector<u64> indirect_tail_brs;
    std::vector<u64> unresolved_brs;

    u64 size() const { return end > start ? (end - start) : 0; }
};

struct ProgramStats {
    u64 total_functions = 0;
    u64 eh_frame_functions = 0;
    u64 plt_stubs_resolved = 0;
    u64 plt_relocs_total = 0;
    u64 extra_export_init_functions = 0;
    u64 extra_bl_functions = 0;
    u64 extra_reloc_functions = 0;

    u64 bl_targets_total = 0;
    u64 bl_targets_resolved_func = 0;
    u64 bl_targets_plt = 0;
    u64 bl_targets_mid_func = 0;
    u64 bl_targets_outside_all = 0;

    u64 br_total = 0;
    u64 br_plt = 0;
    u64 br_jump_tables = 0;
    u64 br_jump_tables_with_bounds = 0;
    u64 br_jump_tables_inferred_len = 0;
    u64 jump_table_total_cases = 0;
    u64 br_indirect_tail_calls = 0;
    u64 br_unresolved = 0;

    u64 exclusive_loads = 0;
    u64 exclusive_stores = 0;
    u64 exclusive_simple_loops = 0;
    u64 exclusive_complex = 0;

    u64 direct_branch_intra_func = 0;
    u64 direct_branch_tail_to_func = 0;
    u64 direct_branch_tail_to_plt = 0;
    u64 direct_branch_cross_mid_func = 0;
    u64 direct_branch_outside_text = 0;
};

struct ProgramAnalysis {
    std::vector<PltStub> plt_stubs;
    std::unordered_map<u64, usize> plt_by_va;
    std::vector<Function> functions;
    std::unordered_map<u64, usize> func_by_start;
    std::unordered_set<u64> reloc_text_targets;
    std::vector<u64> sample_unresolved_brs;
    std::vector<u64> sample_mid_func_bl_targets;
    ProgramStats stats{};
};

ProgramAnalysis analyze_program(const NsoModule& nso, const Mod0Info& mod0, const EhFrameInfo& eh);

}  // namespace b2::analysis
