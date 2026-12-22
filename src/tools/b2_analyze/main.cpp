#include "aarch64/decode.hpp"
#include "analysis/program.hpp"
#include "loader/eh_frame.hpp"
#include "loader/mod0.hpp"
#include "loader/nso.hpp"

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace fs = std::filesystem;

namespace {

// Classify an Itanium-mangled or C symbol into high-level Switch/SDK categories.
std::string classify_symbol(const std::string& name) {
    if (name.starts_with("nvn") || name.starts_with("NVN")) return "NVN (Graphics API)";
    if (name.starts_with("glslc") || name.starts_with("GLSLC")) return "GLSLC (Shader Compiler)";
    if (name.starts_with("_ZN2nn2os")) return "nn::os (Kernel/Threads/Sync/Mem)";
    if (name.starts_with("_ZN2nn2fs")) return "nn::fs (Filesystem)";
    if (name.starts_with("_ZN2nn3hid")) return "nn::hid (Input)";
    if (name.starts_with("_ZN2nn5audio")) return "nn::audio (Audio)";
    if (name.starts_with("_ZN2nn2vi")) return "nn::vi (Display/Layer)";
    if (name.starts_with("_ZN2nn2oe")) return "nn::oe (Applet/Lifecycle)";
    if (name.starts_with("_ZN2nn5codec")) return "nn::codec (Audio/Video Codec)";
    if (name.starts_with("_ZN2nn7account")) return "nn::account";
    if (name.starts_with("_ZN2nn4time")) return "nn::time";
    if (name.starts_with("_ZN2nn8settings")) return "nn::settings";
    if (name.starts_with("_ZN2nn6socket")) return "nn::socket";
    if (name.starts_with("_ZN2nn3ssl")) return "nn::ssl";
    if (name.starts_with("_ZN2nn4nifm")) return "nn::nifm (Network)";
    if (name.starts_with("_ZN2nn7friends") || name.starts_with("_ZN2nn6friend")) return "nn::friends";
    if (name.starts_with("_ZN2nn3err")) return "nn::err";
    if (name.starts_with("_ZN2nn4diag")) return "nn::diag (Logging/Assert)";
    if (name.starts_with("_ZN2nn5prepo")) return "nn::prepo (PlayReport)";
    if (name.starts_with("_ZN2nn6crypto")) return "nn::crypto";
    if (name.starts_with("_ZN2nn2ro")) return "nn::ro (Dynamic NRO)";
    if (name.starts_with("_ZN2nn3nfp") || name.starts_with("_ZN2nn3nfc")) return "nn::nfp/nfc (Amiibo)";
    if (name.starts_with("_ZN2nn3ldn")) return "nn::ldn (Local Wireless)";
    if (name.starts_with("_ZN2nn2nv")) return "nn::nv (NV Driver Alloc)";
    if (name.starts_with("_ZN2nn5swkbd")) return "nn::swkbd";
    if (name.starts_with("_ZN2nn4util")) return "nn::util";
    if (name.starts_with("_ZN2nn4init")) return "nn::init";
    if (name.starts_with("_ZN2nn5album")) return "nn::album";
    if (name.starts_with("_ZN2nn6pctl")) return "nn::pctl";
    if (name.starts_with("_ZN2nn3aoc")) return "nn::aoc (DLC)";
    if (name.starts_with("_ZN2nn")) return "nn::* (Other nnSdk)";
    if (name.starts_with("nn")) return "nn* (C/Init/Misc)";
    if (name.starts_with("__cxa_") || name.starts_with("_Unwind_") || name.starts_with("_Zn") ||
        name.starts_with("_Zd") || name.starts_with("_ZSt") || name.starts_with("_ZNSt")) {
        return "C++ Runtime / ABI / STL";
    }
    if (name.starts_with("pthread_") || name.starts_with("sched_")) return "POSIX Threads";
    if (name.starts_with("av") || name.starts_with("swr_") || name.starts_with("sws_")) return "FFmpeg/Multimedia";
    if (name.starts_with("_Z")) return "Other C++ Symbols";
    return "C Standard Library / Misc";
}

struct LoadedModule {
    b2::NsoModule nso;
    b2::Mod0Info mod0;
    b2::EhFrameInfo eh;
};

void analyze_code(const LoadedModule& mod, std::ostream& os, bool full_mnemonics) {
    const auto text = mod.nso.text_span();
    const b2::u64 text_base = mod.nso.header.text.memory_offset;
    const b2::usize insn_count = text.size() / 4;

    std::array<b2::u64, 9> group_counts{};
    std::map<std::string, b2::u64> mnemonic_counts;
    std::map<std::string, b2::u64> sysreg_mrs;
    std::map<std::string, b2::u64> sysreg_msr;
    std::map<b2::u16, b2::u64> svc_counts;
    std::map<b2::u32, b2::u64> unknown_words;

    b2::u64 bl_count = 0;
    b2::u64 blr_count = 0;
    b2::u64 br_count = 0;
    b2::u64 br_x17_plt_like = 0;
    b2::u64 br_after_add_jt = 0;
    b2::u64 ret_count = 0;
    b2::u64 exclusive_count = 0;
    b2::u64 fp16_count = 0;
    b2::u64 zero_words = 0;
    b2::u64 mod0_header_words = 0;

    // Skip embedded MOD0 header data inside .text: the u32 pointer at .text+4 and the 28-byte MOD0 struct itself.
    auto is_mod0_data = [&](b2::u64 pc) -> bool {
        if (!mod.mod0.found) return false;
        if (pc == text_base + 4) return true;
        return pc >= mod.mod0.mod0_va && pc < (mod.mod0.mod0_va + 0x1C);
    };

    std::unordered_set<b2::u64> bl_targets;
    bl_targets.reserve(65536);

    b2::u32 prev_raw = 0;
    for (b2::usize i = 0; i < insn_count; ++i) {
        const b2::u64 pc = text_base + i * 4;
        if (is_mod0_data(pc)) {
            ++mod0_header_words;
            prev_raw = 0;
            continue;
        }
        const b2::u32 raw = b2::read_le_unchecked<b2::u32>(text.data() + i * 4);
        if (raw == 0) {
            ++zero_words;
            prev_raw = 0;
            continue;
        }
        const auto insn = b2::a64::decode_insn(raw, pc);
        ++group_counts[static_cast<b2::usize>(insn.group)];
        ++mnemonic_counts[insn.mnemonic];

        if (insn.is_call_direct) {
            ++bl_count;
            bl_targets.insert(insn.branch_target);
        }
        if (insn.is_call_indirect) ++blr_count;
        if (insn.is_branch_indirect) {
            ++br_count;
            const b2::u32 rn = (raw >> 5) & 31u;
            if (rn == 17) {
                ++br_x17_plt_like;
            } else if (prev_raw != 0) {
                // Classic Clang AArch64 jump-table ending: ADD xN, xBase, xOff(, lsl #2) ; BR xN
                const auto prev_d = b2::a64::decode_insn(prev_raw, pc - 4);
                if (std::string(prev_d.mnemonic).starts_with("ADD (")) {
                    ++br_after_add_jt;
                }
            }
        }
        if (insn.is_ret) ++ret_count;
        if (insn.is_exclusive) ++exclusive_count;
        if (insn.is_fp16) ++fp16_count;
        if (insn.is_svc) ++svc_counts[insn.svc_imm];
        if (insn.is_mrs) ++sysreg_mrs[b2::a64::sysreg_name(insn.sysreg_enc)];
        if (insn.is_msr) ++sysreg_msr[b2::a64::sysreg_name(insn.sysreg_enc)];
        if (insn.group == b2::a64::InsnGroup::Unknown) {
            ++unknown_words[raw];
        }
        prev_raw = raw;
    }

    const b2::u64 non_zero = insn_count - zero_words - mod0_header_words;
    const b2::u64 unk = group_counts[static_cast<b2::usize>(b2::a64::InsnGroup::Unknown)];
    const double decoded_pct = non_zero > 0 ? (100.0 * static_cast<double>(non_zero - unk) / static_cast<double>(non_zero)) : 100.0;

    os << "  [AArch64 Instruction Census]\n";
    os << "    Total 32-bit words in .text : " << insn_count << " (zero/pad: " << zero_words
       << ", MOD0 header words: " << mod0_header_words << ")\n";
    os << "    Decoded code instructions   : " << (non_zero - unk) << " / " << non_zero
       << " (" << std::fixed << std::setprecision(4) << decoded_pct << "%)\n";
    os << "    Unique mnemonics used       : " << mnemonic_counts.size() << "\n";
    os << "    Control flow                : BL=" << bl_count << " (unique targets=" << bl_targets.size()
       << "), BLR=" << blr_count << ", BR=" << br_count
       << " (BR x17/PLT=" << br_x17_plt_like << ", ADD+BR jump-table=" << br_after_add_jt
       << ", other BR/tail=" << (br_count - br_x17_plt_like - br_after_add_jt)
       << "), RET=" << ret_count << "\n";
    os << "    Special ISA                 : Exclusives(LL/SC)=" << exclusive_count
       << ", LSE_Atomics=" << group_counts[static_cast<b2::usize>(b2::a64::InsnGroup::LseAtomic)]
       << ", Crypto=" << group_counts[static_cast<b2::usize>(b2::a64::InsnGroup::Crypto)]
       << ", FP16=" << fp16_count << "\n";

    os << "    Groups:\n";
    for (b2::usize g = 0; g < group_counts.size(); ++g) {
        if (group_counts[g] == 0) continue;
        const double pct = non_zero > 0 ? (100.0 * static_cast<double>(group_counts[g]) / static_cast<double>(non_zero)) : 0.0;
        os << "      " << std::left << std::setw(14) << b2::a64::group_name(static_cast<b2::a64::InsnGroup>(g))
           << ": " << std::right << std::setw(9) << group_counts[g]
           << " (" << std::fixed << std::setprecision(2) << pct << "%)\n";
    }

    if (!svc_counts.empty()) {
        os << "    SVC calls:\n";
        for (const auto& [imm, cnt] : svc_counts) {
            os << "      SVC #0x" << std::hex << imm << std::dec << " : " << cnt << "\n";
        }
    }
    if (!sysreg_mrs.empty()) {
        os << "    MRS (System Register Reads):\n";
        for (const auto& [reg, cnt] : sysreg_mrs) {
            os << "      " << std::left << std::setw(16) << reg << ": " << cnt << "\n";
        }
    }
    if (!sysreg_msr.empty()) {
        os << "    MSR (System Register Writes):\n";
        for (const auto& [reg, cnt] : sysreg_msr) {
            os << "      " << std::left << std::setw(16) << reg << ": " << cnt << "\n";
        }
    }

    // Compare .eh_frame functions vs unique BL targets
    if (mod.eh.parsed && !mod.eh.functions.empty()) {
        std::unordered_set<b2::u64> eh_starts;
        eh_starts.reserve(mod.eh.functions.size() * 2);
        b2::u64 eh_covered_bytes = 0;
        for (const auto& f : mod.eh.functions) {
            eh_starts.insert(f.start);
            eh_covered_bytes += f.size();
        }
        b2::u64 bl_in_eh = 0;
        b2::u64 bl_outside_eh = 0;
        for (b2::u64 tgt : bl_targets) {
            if (eh_starts.count(tgt)) ++bl_in_eh;
            else ++bl_outside_eh;
        }
        const double cov = text.size() > 0 ? (100.0 * static_cast<double>(eh_covered_bytes) / static_cast<double>(text.size())) : 0.0;
        os << "  [.eh_frame Function Discovery]\n";
        os << "    CIEs=" << mod.eh.cie_count << ", FDEs=" << mod.eh.functions.size()
           << " (with personality=" << mod.eh.fdes_with_personality
           << ", with LSDA=" << mod.eh.fdes_with_lsda << ")\n";
        os << "    .text byte coverage by FDEs : " << eh_covered_bytes << " / " << text.size()
           << " (" << std::fixed << std::setprecision(2) << cov << "%)\n";
        os << "    Unique BL targets matching FDE start : " << bl_in_eh
           << " (outside FDE starts: " << bl_outside_eh << " — typically PLT stubs / asm / mid-fn)\n";
    }

    if (full_mnemonics) {
        std::vector<std::pair<std::string, b2::u64>> sorted(mnemonic_counts.begin(), mnemonic_counts.end());
        std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
        os << "  [Top 45 Mnemonics]\n";
        const b2::usize lim = std::min<b2::usize>(45, sorted.size());
        for (b2::usize i = 0; i < lim; ++i) {
            os << "    " << std::left << std::setw(26) << sorted[i].first << ": " << sorted[i].second << "\n";
        }
    }

    if (!unknown_words.empty()) {
        std::vector<std::pair<b2::u32, b2::u64>> unk_sorted(unknown_words.begin(), unknown_words.end());
        std::sort(unk_sorted.begin(), unk_sorted.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
        os << "  [Sample Unknown Words (unique=" << unk_sorted.size() << ", total=" << unk << ")]\n";
        const b2::usize lim = std::min<b2::usize>(20, unk_sorted.size());
        for (b2::usize i = 0; i < lim; ++i) {
            os << "    0x" << std::right << std::hex << std::setw(8) << std::setfill('0') << unk_sorted[i].first
               << std::dec << std::setfill(' ') << " : " << unk_sorted[i].second << "\n";
        }
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "Usage: b2_analyze <exefs_dir> [--dump-symbols <out_dir>]\n";
        return 1;
    }

    const fs::path exefs_dir = argv[1];
    fs::path dump_dir;
    bool inspect_br = false;
    bool analyze_cfg = false;
    for (int i = 2; i < argc; ++i) {
        if (std::string(argv[i]) == "--dump-symbols" && i + 1 < argc) {
            dump_dir = argv[++i];
            fs::create_directories(dump_dir);
        } else if (std::string(argv[i]) == "--inspect-br") {
            inspect_br = true;
        } else if (std::string(argv[i]) == "--analyze-cfg") {
            analyze_cfg = true;
        }
    }

    std::vector<fs::path> nso_paths;
    for (const auto& entry : fs::directory_iterator(exefs_dir)) {
        if (!entry.is_regular_file()) continue;
        if (entry.path().extension() == ".npdm") continue;
        nso_paths.push_back(entry.path());
    }
    std::sort(nso_paths.begin(), nso_paths.end());

    std::vector<LoadedModule> modules;
    std::unordered_map<std::string, std::string> export_owner;  // symbol -> module filename

    for (const auto& p : nso_paths) {
        LoadedModule m{};
        std::string err;
        if (!b2::load_nso_file(p, m.nso, err)) {
            std::cerr << "[SKIP] " << p.filename().string() << ": " << err << "\n";
            continue;
        }
        if (!b2::parse_mod0(m.nso, m.mod0, err)) {
            std::cerr << "[WARN] " << p.filename().string() << " MOD0: " << err << "\n";
        }
        if (m.mod0.found) {
            std::string eh_err;
            b2::parse_eh_frame(m.nso, m.mod0, m.eh, eh_err);
        }
        for (const auto& sym : m.mod0.symbols) {
            if (sym.is_export() && !export_owner.count(sym.name)) {
                export_owner[sym.name] = m.nso.filename;
            }
        }
        modules.push_back(std::move(m));
    }

    std::cout << "====================================================================\n";
    std::cout << " b2_analyze — Clean-Room Bayonetta 2 ExeFS Reconnaissance Report\n";
    std::cout << "====================================================================\n\n";

    for (const auto& m : modules) {
        const auto& h = m.nso.header;
        std::cout << "--------------------------------------------------------------------\n";
        std::cout << "MODULE: " << m.nso.filename << "  (module_name: \"" << m.nso.module_name << "\")\n";
        std::cout << "  Build ID    : " << m.nso.build_id_hex() << "\n";
        std::cout << "  .text       : VA 0x" << std::hex << h.text.memory_offset
                  << "  size=0x" << h.text.decompressed_size << std::dec
                  << " (" << (h.text.decompressed_size / 1024.0 / 1024.0) << " MiB, compressed=" << h.text_compressed() << ")\n";
        std::cout << "  .rodata     : VA 0x" << std::hex << h.rodata.memory_offset
                  << "  size=0x" << h.rodata.decompressed_size << std::dec
                  << " (" << (h.rodata.decompressed_size / 1024.0 / 1024.0) << " MiB, compressed=" << h.rodata_compressed() << ")\n";
        std::cout << "  .data       : VA 0x" << std::hex << h.data.memory_offset
                  << "  size=0x" << h.data.decompressed_size << std::dec
                  << " (" << (h.data.decompressed_size / 1024.0 / 1024.0) << " MiB, compressed=" << h.data_compressed() << ")\n";
        std::cout << "  .bss        : size=0x" << std::hex << h.bss_size << std::dec
                  << " (" << (h.bss_size / 1024.0 / 1024.0) << " MiB), total image="
                  << (m.nso.image.size() / 1024.0 / 1024.0) << " MiB\n";

        if (!m.nso.api_info.empty()) {
            std::cout << "  [API / Middleware Info (" << m.nso.api_info.size() << " entries)]\n";
            for (const auto& s : m.nso.api_info) {
                std::cout << "    " << s << "\n";
            }
        }

        if (m.mod0.found) {
            b2::u64 import_cnt = 0;
            b2::u64 export_cnt = 0;
            std::map<std::string, b2::u64> import_cats;
            std::map<std::string, b2::u64> import_providers;
            std::vector<std::string> interesting_imports;

            for (const auto& sym : m.mod0.symbols) {
                if (sym.is_import()) {
                    ++import_cnt;
                    ++import_cats[classify_symbol(sym.name)];
                    auto it = export_owner.find(sym.name);
                    const std::string provider = (it != export_owner.end()) ? it->second : "<UNRESOLVED>";
                    ++import_providers[provider];

                    if (sym.name.find("nvn") != std::string::npos ||
                        sym.name.find("glslc") != std::string::npos ||
                        sym.name.find("cxa_throw") != std::string::npos ||
                        sym.name.find("Unwind_Resume") != std::string::npos ||
                        sym.name.find("setjmp") != std::string::npos ||
                        sym.name.find("longjmp") != std::string::npos ||
                        sym.name.find("codec") != std::string::npos ||
                        sym.name.find("Opus") != std::string::npos ||
                        sym.name.find("H264") != std::string::npos ||
                        sym.name.find("nnMain") != std::string::npos) {
                        interesting_imports.push_back(sym.name + "  [" + provider + "]");
                    }
                } else if (sym.is_export()) {
                    ++export_cnt;
                }
            }

            std::map<b2::u32, b2::u64> rela_dyn_types;
            for (const auto& r : m.mod0.rela_dyn) ++rela_dyn_types[r.type];
            std::map<b2::u32, b2::u64> rela_plt_types;
            for (const auto& r : m.mod0.rela_plt) ++rela_plt_types[r.type];

            std::cout << "  [MOD0 & Dynamic Linking]\n";
            std::cout << "    SONAME=" << (m.mod0.soname.empty() ? "<none>" : m.mod0.soname)
                      << ", .init_array=" << m.mod0.init_array.size()
                      << ", .fini_array=" << m.mod0.fini_array.size() << "\n";
            std::cout << "    .dynsym total=" << m.mod0.symbols.size()
                      << " (imports=" << import_cnt << ", exports=" << export_cnt << ")\n";
            std::cout << "    .rela.dyn=" << m.mod0.rela_dyn.size() << " [";
            for (const auto& [t, c] : rela_dyn_types) {
                std::cout << b2::aarch64_reloc_name(t) << "=" << c << " ";
            }
            std::cout << "]\n";
            std::cout << "    .rela.plt=" << m.mod0.rela_plt.size() << " [";
            for (const auto& [t, c] : rela_plt_types) {
                std::cout << b2::aarch64_reloc_name(t) << "=" << c << " ";
            }
            std::cout << "]\n";

            if (import_cnt > 0 && (m.nso.filename == "main" || m.nso.filename == "subsdk0")) {
                std::cout << "  [Import Providers for " << m.nso.filename << "]\n";
                for (const auto& [prov, c] : import_providers) {
                    std::cout << "    " << std::left << std::setw(20) << prov << ": " << c << "\n";
                }
                std::cout << "  [Import Categories for " << m.nso.filename << "]\n";
                std::vector<std::pair<std::string, b2::u64>> cats(import_cats.begin(), import_cats.end());
                std::sort(cats.begin(), cats.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
                for (const auto& [cat, c] : cats) {
                    std::cout << "    " << std::left << std::setw(36) << cat << ": " << c << "\n";
                }
                if (!interesting_imports.empty()) {
                    std::cout << "  [Key Sentinel Imports (NVN/GLSLC/Exceptions/Codec/setjmp)]\n";
                    const b2::usize lim = std::min<b2::usize>(40, interesting_imports.size());
                    for (b2::usize i = 0; i < lim; ++i) {
                        std::cout << "    " << interesting_imports[i] << "\n";
                    }
                    if (interesting_imports.size() > lim) {
                        std::cout << "    ... (" << (interesting_imports.size() - lim) << " more)\n";
                    }
                }
            }

            if (!dump_dir.empty()) {
                std::ofstream imp_out(dump_dir / ("imports_" + m.nso.filename + ".txt"));
                std::ofstream exp_out(dump_dir / ("exports_" + m.nso.filename + ".txt"));
                for (const auto& sym : m.mod0.symbols) {
                    if (sym.is_import()) {
                        auto it = export_owner.find(sym.name);
                        imp_out << sym.name << "\t" << (it != export_owner.end() ? it->second : "<UNRESOLVED>")
                                << "\t" << classify_symbol(sym.name) << "\n";
                    } else if (sym.is_export()) {
                        exp_out << "0x" << std::hex << sym.value << std::dec << "\t"
                                << sym.size << "\t" << sym.name << "\n";
                    }
                }
            }
        }

        const bool is_primary = (m.nso.filename == "main" || m.nso.filename == "subsdk0");
        if (analyze_cfg && m.nso.filename == "main") {
            const auto prog = b2::analysis::analyze_program(m.nso, m.mod0, m.eh);
            const auto& st = prog.stats;
            std::cout << "  [Phase 1B — Program & CFG Recovery (main)]\n";
            std::cout << "    Total functions recovered     : " << st.total_functions
                      << " (eh_frame=" << st.eh_frame_functions
                      << ", PLT=" << st.plt_stubs_resolved
                      << ", export/init=" << st.extra_export_init_functions
                      << ", extra_BL=" << st.extra_bl_functions
                      << ", extra_reloc=" << st.extra_reloc_functions << ")\n";
            std::cout << "    PLT stubs resolved            : " << st.plt_stubs_resolved
                      << " / " << st.plt_relocs_total << "\n";
            std::cout << "    Unique BL targets             : " << st.bl_targets_total
                      << " (func_start=" << st.bl_targets_resolved_func
                      << ", PLT=" << st.bl_targets_plt
                      << ", mid_func=" << st.bl_targets_mid_func
                      << ", outside=" << st.bl_targets_outside_all << ")\n";
            std::cout << "    BR classification (total=" << st.br_total << "):\n";
            std::cout << "      PLT stubs                   : " << st.br_plt << "\n";
            std::cout << "      Jump Tables recovered       : " << st.br_jump_tables
                      << " (bounds_checked=" << st.br_jump_tables_with_bounds
                      << ", inferred_len=" << st.br_jump_tables_inferred_len
                      << ", total_cases=" << st.jump_table_total_cases << ")\n";
            std::cout << "      Indirect Tail Calls (vtable): " << st.br_indirect_tail_calls << "\n";
            std::cout << "      Unresolved BR               : " << st.br_unresolved << "\n";
            std::cout << "    Exclusive LL/SC census        : loads=" << st.exclusive_loads
                      << ", stores=" << st.exclusive_stores
                      << " (local_pair=" << st.exclusive_simple_loops
                      << ", non_local=" << st.exclusive_complex << ")\n";
            std::cout << "    Direct branches (B/B.cc/CBZ/TBZ): intra_func=" << st.direct_branch_intra_func
                      << ", tail_to_func=" << st.direct_branch_tail_to_func
                      << ", tail_to_plt=" << st.direct_branch_tail_to_plt
                      << ", cross_mid_func=" << st.direct_branch_cross_mid_func
                      << ", outside_text=" << st.direct_branch_outside_text << "\n";

            if (!prog.sample_mid_func_bl_targets.empty()) {
                std::cout << "    Sample mid-func BL targets    :";
                for (b2::u64 v : prog.sample_mid_func_bl_targets) {
                    std::cout << " 0x" << std::hex << v << std::dec;
                }
                std::cout << "\n";
            }
            if (!prog.sample_unresolved_brs.empty()) {
                std::cout << "    Sample UNRESOLVED BR windows:\n";
                const b2::u64 tb = m.nso.header.text.memory_offset;
                const b2::usize lim = std::min<b2::usize>(8, prog.sample_unresolved_brs.size());
                for (b2::usize s = 0; s < lim; ++s) {
                    const b2::u64 br_pc = prog.sample_unresolved_brs[s];
                    std::cout << "      --- BR at 0x" << std::hex << br_pc << std::dec << " ---\n";
                    const b2::u64 lo = (br_pc >= tb + 40) ? (br_pc - 40) : tb;
                    for (b2::u64 pc = lo; pc <= br_pc; pc += 4) {
                        const b2::u32 raw = b2::read_le_unchecked<b2::u32>(m.nso.image.data() + pc);
                        const auto di = b2::a64::decode_insn(raw, pc);
                        std::cout << "        0x" << std::hex << pc << std::dec << ": " << b2::a64::format_insn(di) << "\n";
                    }
                }
            }
            return 0;
        }
        if (inspect_br && m.nso.filename == "main") {
            const auto text = m.nso.text_span();
            const b2::u64 text_base = m.nso.header.text.memory_offset;
            int shown_jt = 0, shown_other = 0, shown_plt = 0;
            std::cout << "=== SAMPLE BR WINDOWS IN MAIN ===\n";
            for (b2::usize i = 10; i < text.size() / 4; ++i) {
                const b2::u32 raw = b2::read_le_unchecked<b2::u32>(text.data() + i * 4);
                const auto d = b2::a64::decode_insn(raw, text_base + i * 4);
                if (d.op != b2::a64::Opcode::BR) continue;
                const auto prev = b2::a64::decode_insn(b2::read_le_unchecked<b2::u32>(text.data() + (i - 1) * 4), text_base + (i - 1) * 4);
                bool take = false;
                const char* tag = "OTHER";
                if (d.rn == 17) {
                    tag = "PLT";
                    if (shown_plt < 3) { ++shown_plt; take = true; }
                } else if (prev.op == b2::a64::Opcode::ADD_SHIFT || prev.op == b2::a64::Opcode::ADD_EXT || prev.op == b2::a64::Opcode::ADD_IMM) {
                    tag = "ADD+BR";
                    if (shown_jt < 6) { ++shown_jt; take = true; }
                } else {
                    if (shown_other < 8) { ++shown_other; take = true; }
                }
                if (!take) continue;
                std::cout << "--- [" << tag << "] BR at 0x" << std::hex << d.pc << std::dec << " ---\n";
                const b2::usize start = (i > 12) ? (i - 12) : 0;
                for (b2::usize j = start; j <= i; ++j) {
                    const b2::u32 w = b2::read_le_unchecked<b2::u32>(text.data() + j * 4);
                    const auto di = b2::a64::decode_insn(w, text_base + j * 4);
                    std::cout << "  0x" << std::hex << di.pc << std::dec << ": " << b2::a64::format_insn(di) << "\n";
                }
                if (shown_jt >= 6 && shown_other >= 8 && shown_plt >= 3) break;
            }
            return 0;
        }
        analyze_code(m, std::cout, is_primary);
        std::cout << "\n";
    }

    return 0;
}
