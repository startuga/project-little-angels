#include "analysis/program.hpp"
#include "loader/eh_frame.hpp"
#include "loader/mod0.hpp"
#include "loader/nso.hpp"
#include "recomp/game_patches.hpp"
#include "recomp/lifter.hpp"

#include <chrono>
#include <filesystem>
#include <iostream>
#include <string>

int main(int argc, char** argv) {
    if (argc < 3) {
        std::cerr << "Usage: b2_recomp <path_to_main_nso> <out_dir> [--shards N] [--pc-comments]\n";
        return 1;
    }

    const std::filesystem::path main_path = argv[1];
    const std::filesystem::path out_dir = argv[2];
    b2::recomp::RecompOptions opts{};

    for (int i = 3; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--shards" && i + 1 < argc) {
            opts.num_shards = static_cast<b2::u32>(std::stoul(argv[++i]));
        } else if (arg == "--pc-comments") {
            opts.emit_pc_comments = true;
        } else if (arg == "--only-trampolines") {
            opts.only_trampolines = true;
        }
    }

    const auto t0 = std::chrono::steady_clock::now();

    b2::NsoModule nso{};
    b2::Mod0Info mod0{};
    b2::EhFrameInfo eh{};
    std::string err;

    if (!b2::load_nso_file(main_path, nso, err)) {
        std::cerr << "[ERROR] load_nso_file: " << err << "\n";
        return 1;
    }
    if (!b2::parse_mod0(nso, mod0, err)) {
        std::cerr << "[ERROR] parse_mod0: " << err << "\n";
        return 1;
    }
    if (!b2::parse_eh_frame(nso, mod0, eh, err)) {
        std::cerr << "[ERROR] parse_eh_frame: " << err << "\n";
        return 1;
    }

    std::cout << "[b2_recomp] Loaded " << main_path.filename().string()
              << " (Build ID " << nso.build_id_hex() << ", .text=" << nso.header.text.decompressed_size << " bytes)\n";

    const auto prog = b2::analysis::analyze_program(nso, mod0, eh);
    std::cout << "[b2_recomp] Analyzed CFG: " << prog.stats.total_functions << " functions, "
              << prog.stats.plt_stubs_resolved << " PLT stubs, "
              << prog.stats.br_jump_tables << " jump tables (" << prog.stats.br_unresolved << " unresolved BR)\n";

    b2::recomp::RecompStats stats{};
    if (!b2::recomp::emit_recompiled_project(nso, mod0, prog, out_dir, opts, stats, err)) {
        std::cerr << "[ERROR] emit_recompiled_project: " << err << "\n";
        return 1;
    }

    const auto t1 = std::chrono::steady_clock::now();
    const double secs = std::chrono::duration<double>(t1 - t0).count();

    std::cout << "[b2_recomp] Emitted " << stats.functions_emitted << " functions + "
              << stats.plt_thunks_emitted << " PLT thunks into " << out_dir.string()
              << " (" << opts.num_shards << " shards) in " << secs << "s\n";
    std::cout << "[b2_recomp] Instructions lifted: " << stats.insns_lifted
              << ", unsupported: " << stats.insns_unsupported << "\n";
    std::cout << "[b2_recomp] Changes to the game: " << stats.game_patches << " of " << b2::recomp::game_patch_count() << "\n";

    if (!stats.unsupported_mnemonics.empty()) {
        std::cout << "[b2_recomp] Unsupported mnemonics:\n";
        for (const auto& [mn, cnt] : stats.unsupported_mnemonics) {
            std::cout << "  " << mn << " : " << cnt << "\n";
        }
        return 2;
    }
    return 0;
}
