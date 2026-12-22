#include "runtime/image_loader.hpp"

#include "hle/hle_registry.hpp"
#include "runtime/dispatch.hpp"
#include "runtime/memory.hpp"

#include <cstdio>
#include <cstring>
#include <unordered_map>

namespace b2::rt {

namespace {

struct GlobalBumpAlloc {
    u64 cur = kHleGlobalsBase;
    u64 alloc_bytes(const void* data, usize size, u64 align = 16) {
        cur = (cur + align - 1) & ~(align - 1);
        const u64 addr = cur;
        cur += size;
        if (data) {
            std::memcpy(g_mem_base + addr, data, size);
        } else {
            std::memset(g_mem_base + addr, 0, size);
        }
        return addr;
    }
    u64 alloc_u32(u32 v) { return alloc_bytes(&v, 4, 4); }
    u64 alloc_u64(u64 v) { return alloc_bytes(&v, 8, 8); }
};

void hle_pure_virtual_trap(CpuContext& ctx) {
    b2::hle::unimplemented_import_trap(ctx, "__cxa_pure_virtual");
}

}  // namespace

bool load_main_image_for_runtime(const std::filesystem::path& main_nso_path,
                                 LoadedGameImage& out,
                                 std::string& error) {
    out = LoadedGameImage{};
    if (!load_nso_file(main_nso_path, out.nso, error)) {
        return false;
    }
    if (!parse_mod0(out.nso, out.mod0, error)) {
        return false;
    }

    if (!mem_reserve_arena(kArenaReserveBytes)) {
        error = "VirtualAlloc failed to reserve 6 GiB guest arena";
        return false;
    }

    // Commit main stack, HLE globals page, and full `main` virtual image
    if (!mem_commit_range(kMainStackBase, kMainStackSize) ||
        !mem_commit_range(kHleGlobalsBase, kHleGlobalsSize) ||
        !mem_commit_range(kMainImageBase, out.nso.image.size())) {
        error = "VirtualAlloc MEM_COMMIT failed for base regions";
        return false;
    }

    g_image_base = kMainImageBase;
    out.image_base = kMainImageBase;
    std::memcpy(g_mem_base + kMainImageBase, out.nso.image.data(), out.nso.image.size());

    // Populate imported SDK / CRT global data objects (verified in Phase 2 pre-flight audit)
    GlobalBumpAlloc galloc{};
    std::unordered_map<std::string, u64> imported_data_va;

    // 1. Standard single-precision math constants & polynomial tables from nn::util::detail
    static constexpr u32 kSinCoeffs[5] = {0x32d46a65u, 0x36391b32u, 0x39500fbdu, 0x3c088896u, 0x3e2aaaabu};
    static constexpr u32 kCosCoeffs[5] = {0x348cb96fu, 0x37cfc9cfu, 0x3ab60a5du, 0x3d2aaaa8u, 0x3f000000u};
    static constexpr u32 kAtanCoeffs[8] = {
        0x3b2a9ee0u, 0x3c779461u, 0x3d28c035u, 0x3d97423au,
        0x3dd8e5c1u, 0x3e115626u, 0x3e4cb738u, 0x3eaaaa56u
    };
    imported_data_va["_ZN2nn4util6detail15SinCoefficientsE"] = galloc.alloc_bytes(kSinCoeffs, sizeof(kSinCoeffs), 16);
    imported_data_va["_ZN2nn4util6detail15CosCoefficientsE"] = galloc.alloc_bytes(kCosCoeffs, sizeof(kCosCoeffs), 16);
    imported_data_va["_ZN2nn4util6detail16AtanCoefficientsE"] = galloc.alloc_bytes(kAtanCoeffs, sizeof(kAtanCoeffs), 16);
    imported_data_va["_ZN2nn4util6detail7FloatPiE"] = galloc.alloc_u32(0x40490fdbu);
    imported_data_va["_ZN2nn4util6detail8Float2PiE"] = galloc.alloc_u32(0x40c90fdbu);
    imported_data_va["_ZN2nn4util6detail15FloatPiDivided2E"] = galloc.alloc_u32(0x3fc90fdbu);
    imported_data_va["_ZN2nn4util6detail16Float1Divided2PiE"] = galloc.alloc_u32(0x3e22f983u);
    imported_data_va["_ZN2nn4util6detail22FloatQuaternionEpsilonE"] = galloc.alloc_u32(0x3727c5acu);

    // 2. Standard C FILE* pointers (`stdin`, `stdout`, `stderr` are FILE* globals in musl/Switch!)
    const u64 fake_stdin_file  = galloc.alloc_bytes(nullptr, 64, 16);
    const u64 fake_stdout_file = galloc.alloc_bytes(nullptr, 64, 16);
    const u64 fake_stderr_file = galloc.alloc_bytes(nullptr, 64, 16);
    imported_data_va["stdin"]  = galloc.alloc_u64(fake_stdin_file);
    imported_data_va["stdout"] = galloc.alloc_u64(fake_stdout_file);
    imported_data_va["stderr"] = galloc.alloc_u64(fake_stderr_file);

    // 3. C++ ABI RTTI & std::length_error vtables (80-byte zeroed tables with valid synthetic slots)
    imported_data_va["_ZTVN10__cxxabiv117__class_type_infoE"]    = galloc.alloc_bytes(nullptr, 96, 16);
    imported_data_va["_ZTVN10__cxxabiv120__si_class_type_infoE"] = galloc.alloc_bytes(nullptr, 96, 16);
    imported_data_va["_ZTVN10__cxxabiv121__vmi_class_type_infoE"] = galloc.alloc_bytes(nullptr, 96, 16);
    imported_data_va["_ZTVSt12length_error"]                     = galloc.alloc_bytes(nullptr, 64, 16);

    // 4. Linker section boundary markers
    imported_data_va["__rel_dyn_start"] = kMainImageBase + out.mod0.rela_va;
    imported_data_va["__rel_dyn_end"]   = kMainImageBase + out.mod0.rela_va + out.mod0.relasz;
    imported_data_va["__rel_plt_start"] = kMainImageBase + out.mod0.jmprel_va;
    imported_data_va["__rel_plt_end"]   = kMainImageBase + out.mod0.jmprel_va + out.mod0.pltrelsz;

    // Resolve export entry points
    for (const auto& sym : out.mod0.symbols) {
        if (!sym.is_export()) continue;
        if (sym.name == "nninitStartup") out.nn_init_startup_va = sym.value;
        else if (sym.name == "_init") out.init_va = sym.value;
        else if (sym.name == "nnMain") out.nn_main_va = sym.value;
    }

    // Apply all .rela.dyn relocations (RELATIVE, GLOB_DAT, ABS64)
    for (const auto& r : out.mod0.rela_dyn) {
        const u64 loc = kMainImageBase + r.offset;
        if (r.type == 1027u) {  // R_AARCH64_RELATIVE
            const u64 val = static_cast<u64>(static_cast<i64>(kMainImageBase) + r.addend);
            mem_write<u64>(loc, val);
            ++out.relocs_applied;
        } else if (r.type == 1025u || r.type == 257u) {  // GLOB_DAT / ABS64
            if (r.sym_index >= out.mod0.symbols.size()) {
                ++out.relocs_unresolved;
                continue;
            }
            const auto& sym = out.mod0.symbols[r.sym_index];
            u64 resolved = 0;
            bool ok = false;

            if (sym.shndx != 0) {
                resolved = kMainImageBase + sym.value;
                ok = true;
            } else {
                auto dit = imported_data_va.find(sym.name);
                if (dit != imported_data_va.end()) {
                    resolved = dit->second;
                    ok = true;
                } else {
                    // Function symbol referenced via GOT or vtable ABS64 (e.g. __cxa_pure_virtual, glslc*, strdup)
                    auto fn = b2::hle::find_import(sym.name.c_str());
                    if (!fn && sym.name == "__cxa_pure_virtual") {
                        fn = &hle_pure_virtual_trap;
                    }
                    resolved = b2::hle::alloc_synthetic_fn_va(sym.name.c_str(), fn);
                    ok = true;
                }
            }

            if (ok) {
                const u64 final_val = static_cast<u64>(static_cast<i64>(resolved) + r.addend);
                mem_write<u64>(loc, final_val);
                ++out.relocs_applied;
            } else {
                ++out.relocs_unresolved;
            }
        }
    }

    return true;
}

}  // namespace b2::rt
