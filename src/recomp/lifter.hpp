#pragma once

#include "analysis/program.hpp"
#include "loader/mod0.hpp"
#include "loader/nso.hpp"

#include <filesystem>
#include <map>
#include <string>

namespace b2::recomp {

struct RecompOptions {
    u32 num_shards = 64;
    bool emit_pc_comments = false;
    bool emit_hle_stubs = true;
    bool only_trampolines = false;
};

struct RecompStats {
    u64 functions_emitted = 0;
    u64 plt_thunks_emitted = 0;
    u64 insns_lifted = 0;
    u64 insns_unsupported = 0;
    u64 game_patches = 0;  // See recomp/game_patches.hpp
    std::map<std::string, u64> unsupported_mnemonics;
};

// Sanitize an ELF/Itanium symbol name into a valid C++ identifier.
std::string sanitize_ident(const std::string& sym);

// Emit a single function's C++20 body (useful both for sharded output and unit tests).
void emit_function_cpp(const NsoModule& nso,
                       const analysis::ProgramAnalysis& prog,
                       const analysis::Function& fn,
                       const RecompOptions& opts,
                       std::ostream& os,
                       RecompStats& stats);

// Emit the full sharded C++20 project for `main` into `out_dir`.
bool emit_recompiled_project(const NsoModule& nso,
                             const Mod0Info& mod0,
                             const analysis::ProgramAnalysis& prog,
                             const std::filesystem::path& out_dir,
                             const RecompOptions& opts,
                             RecompStats& stats,
                             std::string& error);

}  // namespace b2::recomp
