#pragma once

#include "common/types.hpp"
#include "loader/mod0.hpp"
#include "loader/nso.hpp"

#include <filesystem>
#include <string>

namespace b2::rt {

// Standard fixed guest memory layout inside the 6 GiB VirtualAlloc arena:
//   0x0000_0000 .. 0x0001_0000 : Unmapped null-guard page
//   0x0100_0000 .. 0x0140_0000 : Main thread stack (4 MiB committed, 1 MiB+ usable)
//   0x0200_0000 .. 0x0500_0000 : Worker thread / fiber stacks & HLE scratch pool
//   0x0600_0000 .. 0x06FF_FFFF : Synthetic HLE function pointer VAs (dispatch_register_dynamic)
//   0x0700_0000 .. 0x07FF_FFFF : Imported SDK/CRT global data objects (math constants, FILE*, RTTI vtables)
//   0x0800_0000 .. 0x0C87_0000 : Bayonetta 2 `main` NSO image (72.40 MiB)
//   0x1000_0000 .. 0x1_5000_0000 : Guest heap & NVN memory pools (up to ~5 GiB)
constexpr u64 kArenaReserveBytes = 6ULL * 1024 * 1024 * 1024;
constexpr u64 kMainStackBase     = 0x01000000ULL;
constexpr u64 kMainStackSize     = 0x00400000ULL;  // 4 MiB
constexpr u64 kHleGlobalsBase    = 0x07000000ULL;
constexpr u64 kHleGlobalsSize    = 0x00100000ULL;  // 1 MiB
constexpr u64 kMainImageBase     = 0x08000000ULL;
constexpr u64 kHeapBase          = 0x10000000ULL;

struct LoadedGameImage {
    NsoModule nso;
    Mod0Info mod0;
    u64 image_base = kMainImageBase;
    u64 main_stack_top = kMainStackBase + kMainStackSize - 0x100;
    u64 nn_init_startup_va = 0;
    u64 init_va = 0;
    u64 nn_main_va = 0;
    u64 relocs_applied = 0;
    u64 relocs_unresolved = 0;
};

// Reserve the virtual arena, load `main` NSO into guest memory at kMainImageBase,
// populate imported SDK/CRT data globals, and apply all .rela.dyn relocations.
bool load_main_image_for_runtime(const std::filesystem::path& main_nso_path,
                                 LoadedGameImage& out,
                                 std::string& error);

}  // namespace b2::rt
