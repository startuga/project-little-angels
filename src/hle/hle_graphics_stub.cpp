#include "hle/hle_registry.hpp"

#include "gfx/nvn_vulkan.hpp"
#include "runtime/memory.hpp"

#include <array>
#include <atomic>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace b2::hle {

std::uint64_t g_nvn_max_frames = 0;  // mirrored into b2::gfx::nvn_config()
std::uint32_t g_nvn_vsync_ms = 0;
std::string g_nvn_dump_dir;

namespace {

using namespace b2::rt;

// =============================================================================
// nv::Graphics Allocator & Init
// =============================================================================

void hle_nv_set_alloc(CpuContext&) { hle_log("nv", "SetGraphicsAllocator()"); }
void hle_nv_set_devtools_alloc(CpuContext&) { hle_log("nv", "SetGraphicsDevtoolsAllocator()"); }
void hle_nv_init_graphics(CpuContext& ctx) {
    hle_log("nv", "InitializeGraphics(addr=0x%llx, size=0x%llx)",
            static_cast<unsigned long long>(ctx.x[0]),
            static_cast<unsigned long long>(ctx.x[1]));
}

// =============================================================================
// NVN Bootstrap, Device Property Queries & Dispatch to Real Vulkan 1.3 Backend
// =============================================================================

constexpr std::size_t kMaxNvnProcs = 512;

struct NvnProcSlot {
    std::string name;
    HleFn target = nullptr;
    std::atomic<u64> calls{0};
};

std::mutex g_nvn_mtx;
std::array<NvnProcSlot, kMaxNvnProcs> g_nvn_slots;
std::unordered_map<std::string, std::size_t> g_nvn_name_to_slot;
std::size_t g_nvn_slot_count = 0;
std::unordered_set<u32> g_nvn_seen_pnames;

void nvn_ret_true(CpuContext& ctx) { ctx.x[0] = 1; }
void nvn_ret_void(CpuContext&) {}

template <std::size_t I>
void nvn_trampoline(CpuContext& ctx) {
    const u64 prev = g_nvn_slots[I].calls.fetch_add(1, std::memory_order_relaxed);
    if (prev == 0 && !g_nvn_dump_dir.empty() &&
        (g_nvn_slots[I].target == &nvn_ret_void || g_nvn_slots[I].target == &nvn_ret_true)) {
        std::fprintf(stderr, "[NVN:UNIMPL] First call to stubbed %s\n", g_nvn_slots[I].name.c_str());
    }
    g_nvn_slots[I].target(ctx);
}

template <std::size_t... Is>
constexpr std::array<HleFn, sizeof...(Is)> make_nvn_trampolines(std::index_sequence<Is...>) {
    return {&nvn_trampoline<Is>...};
}

constexpr auto kNvnTrampolines = make_nvn_trampolines(std::make_index_sequence<kMaxNvnProcs>{});

void nvn_device_get_integer(CpuContext& ctx) {
    // Official Switch / Maxwell NVNdeviceInfo enum values (NVN 53.x)
    const u32 pname = static_cast<u32>(ctx.x[1]);
    const u64 out_va = ctx.x[2];
    i32 val = 1;
    switch (pname) {
        case 0:  val = 53; break;        // API_MAJOR_VERSION
        case 1:  val = 200; break;       // API_MINOR_VERSION
        case 2:  val = 14; break;        // UNIFORM_BUFFER_BINDINGS_PER_STAGE
        case 3:  val = 65536; break;     // MAX_UNIFORM_BUFFER_SIZE
        case 4:  val = 256; break;       // UNIFORM_BUFFER_ALIGNMENT
        case 5:  val = 8; break;         // COLOR_BUFFER_BINDINGS
        case 6:  val = 16; break;        // VERTEX_BUFFER_BINDINGS
        case 7:  val = 4; break;         // TRANSFORM_FEEDBACK_BUFFER_BINDINGS
        case 8:  val = 16; break;        // SHADER_STORAGE_BUFFER_BINDINGS_PER_STAGE
        case 9:  val = 32; break;        // TEXTURE_BINDINGS_PER_STAGE
        case 10: val = 16; break;        // COUNTER_ALIGNMENT
        case 11: val = 4; break;         // TRANSFORM_FEEDBACK_BUFFER_ALIGNMENT
        case 12: val = 4; break;         // TRANSFORM_FEEDBACK_CONTROL_ALIGNMENT
        case 13: val = 4; break;         // INDIRECT_DRAW_ALIGNMENT
        case 14: val = 16; break;        // VERTEX_ATTRIBUTES
        case 15: val = 32; break;        // TEXTURE_DESCRIPTOR_SIZE
        case 16: val = 32; break;        // SAMPLER_DESCRIPTOR_SIZE
        case 17: val = 256; break;       // RESERVED_TEXTURE_DESCRIPTORS
        case 18: val = 256; break;       // RESERVED_SAMPLER_DESCRIPTORS
        case 19: val = 4; break;         // COMMAND_BUFFER_COMMAND_ALIGNMENT
        case 20: val = 8; break;         // COMMAND_BUFFER_CONTROL_ALIGNMENT
        case 21: val = 64; break;        // COMMAND_BUFFER_MIN_COMMAND_SIZE
        case 22: val = 64; break;        // COMMAND_BUFFER_MIN_CONTROL_SIZE
        case 23: val = 2; break;         // SHADER_SCRATCH_MEMORY_SCALE_FACTOR_MINIMUM
        case 24: val = 256; break;       // SHADER_SCRATCH_MEMORY_SCALE_FACTOR_RECOMMENDED
        case 25: val = 4096; break;      // SHADER_SCRATCH_MEMORY_ALIGNMENT
        case 26: val = 131072; break;    // SHADER_SCRATCH_MEMORY_GRANULARITY
        case 27: val = 16384; break;     // MAX_2D_TEXTURE_SIZE
        case 28: val = 2048; break;      // MAX_3D_TEXTURE_SIZE
        case 29: val = 16384; break;     // MAX_CUBE_MAP_TEXTURE_SIZE
        case 30: val = 16384; break;     // MAX_RECTANGLE_TEXTURE_SIZE
        case 31: val = 2048; break;      // MAX_TEXTURE_ARRAY_LAYERS
        case 32: val = 16; break;        // MAX_VIEWPORTS
        case 36: val = 1048576; break;   // MAX_TEXTURE_POOL_SIZE
        case 37: val = 4096; break;      // MAX_SAMPLER_POOL_SIZE
        case 40: val = 1; break;         // GLSLC_MAX_SUPPORTED_GPU_CODE_MAJOR_VERSION
        case 41: val = 1; break;         // GLSLC_MIN_SUPPORTED_GPU_CODE_MAJOR_VERSION
        case 42: val = 16; break;        // GLSLC_MAX_SUPPORTED_GPU_CODE_MINOR_VERSION
        case 43: val = 0; break;         // GLSLC_MIN_SUPPORTED_GPU_CODE_MINOR_VERSION
        case 50: val = 65536; break;     // MEMORY_POOL_PAGE_SIZE
        case 56: val = 4; break;         // INDIRECT_DISPATCH_ALIGNMENT
        case 59: val = 32; break;        // SHADER_STORAGE_BUFFER_ALIGNMENT
        case 61: val = 4; break;         // MAX_TEXTURES_PER_WINDOW
        case 66: val = 65536; break;     // QUEUE_COMMAND_MEMORY_MIN_SIZE
        case 67: val = 65536; break;     // QUEUE_COMMAND_MEMORY_DEFAULT_SIZE
        case 68: val = 4096; break;      // QUEUE_COMMAND_MEMORY_MIN_FLUSH_THRESHOLD
        case 69: val = 4096; break;      // QUEUE_CONTROL_MEMORY_MIN_SIZE
        case 70: val = 16384; break;     // QUEUE_CONTROL_MEMORY_DEFAULT_SIZE
        case 71: val = 4096; break;      // QUEUE_CONTROL_MEMORY_GRANULARITY
        case 72: val = 4096; break;      // QUEUE_COMMAND_MEMORY_GRANULARITY
        case 73: val = 16384; break;     // QUEUE_COMPUTE_MEMORY_MIN_SIZE
        case 74: val = 262144; break;    // QUEUE_COMPUTE_MEMORY_DEFAULT_SIZE
        case 75: val = 256; break;       // QUEUE_COMPUTE_MEMORY_GRANULARITY
        case 76: val = 256; break;       // QUEUE_COMPUTE_MEMORY_MIN_FLUSH_THRESHOLD
        case 87: val = 1024; break;      // SHADER_CODE_MEMORY_POOL_PADDING_SIZE
        default: val = 256; break;
    }
    {
        std::lock_guard<std::mutex> lk(g_nvn_mtx);
        if (g_nvn_seen_pnames.insert(pname).second) {
            hle_log("NVN", "nvnDeviceGetInteger(pname=%u) -> %d", pname, val);
        }
    }
    if (out_va) mem_write<i32>(out_va, val);
}

void hle_nvn_get_proc_address(CpuContext& ctx) {
    const std::string name = read_guest_cstr(ctx.x[1]);

    HleFn fn = nullptr;
    if (name == "nvnDeviceGetInteger") {
        fn = &nvn_device_get_integer;
    } else if (name.find("GetProcAddress") != std::string::npos) {
        fn = &hle_nvn_get_proc_address;
    } else if (auto real_vk_fn = b2::gfx::nvn_resolve_proc(name)) {
        fn = real_vk_fn;
    } else if (name.find("Finalize") != std::string::npos || name.find("Set") != std::string::npos ||
               name.find("Begin") != std::string::npos || name.find("Submit") != std::string::npos ||
               name.find("Flush") != std::string::npos || name.find("Finish") != std::string::npos ||
               name.find("Clear") != std::string::npos ||
               name.find("Bind") != std::string::npos || name.find("Copy") != std::string::npos ||
               name.find("Register") != std::string::npos || name.find("Barrier") != std::string::npos) {
        fn = &nvn_ret_void;
    } else {
        fn = &nvn_ret_true;
    }

    HleFn wrapped = fn;
    {
        std::lock_guard<std::mutex> lk(g_nvn_mtx);
        auto it = g_nvn_name_to_slot.find(name);
        if (it != g_nvn_name_to_slot.end()) {
            wrapped = kNvnTrampolines[it->second];
        } else if (g_nvn_slot_count < kMaxNvnProcs) {
            const std::size_t idx = g_nvn_slot_count++;
            g_nvn_slots[idx].name = name;
            g_nvn_slots[idx].target = fn;
            g_nvn_name_to_slot[name] = idx;
            wrapped = kNvnTrampolines[idx];
        }
    }

    const std::string key = "nvn_proc__" + name;
    ctx.x[0] = alloc_synthetic_fn_va(key.c_str(), wrapped);
}

void hle_nvn_bootstrap_loader(CpuContext& ctx) {
    const std::string name = read_guest_cstr(ctx.x[0]);
    hle_log("NVN", "=== nvnBootstrapLoader(\"%s\") ===", name.c_str());
    if (name == "nvnDeviceGetProcAddress") {
        ctx.x[0] = alloc_synthetic_fn_va("nvnDeviceGetProcAddress", &hle_nvn_get_proc_address);
        return;
    }
    ctx.x[0] = alloc_synthetic_fn_va(("nvn_boot__" + name).c_str(), &nvn_ret_true);
}

// =============================================================================
// GLSLC (subsdk0) — Bayonetta 2 uses 100% precompiled BNSH shaders!
// =============================================================================

void hle_glslc_log_zero(CpuContext& ctx) { ctx.x[0] = 0; }
void hle_glslc_init(CpuContext& ctx) { hle_log("GLSLC", "glslcInitialize()"); ctx.x[0] = 1; }
void hle_glslc_compile(CpuContext& ctx) { hle_log("GLSLC", "glslcCompile() CALLED AT RUNTIME!"); ctx.x[0] = 0; }

}  // namespace

void register_all_graphics() {
    register_import("_ZN2nv20SetGraphicsAllocatorEPFPvmmS0_EPFvS0_S0_EPFS0_S0_mS0_ES0_", &hle_nv_set_alloc);
    register_import("_ZN2nv28SetGraphicsDevtoolsAllocatorEPFPvmmS0_EPFvS0_S0_EPFS0_S0_mS0_ES0_", &hle_nv_set_devtools_alloc);
    register_import("_ZN2nv18InitializeGraphicsEPvm", &hle_nv_init_graphics);
    register_import("nvnBootstrapLoader", &hle_nvn_bootstrap_loader);

    register_import("glslcInitialize", &hle_glslc_init);
    register_import("glslcFinalize", &hle_glslc_log_zero);
    register_import("glslcCompile", &hle_glslc_compile);
    register_import("glslcCompilePreSpecialized", &hle_glslc_compile);
    register_import("glslcCompileSpecialized", &hle_glslc_compile);
    register_import("glslcGetDefaultOptions", &hle_glslc_log_zero);
    register_import("glslcGetVersion", &hle_glslc_log_zero);
    register_import("glslcSetAllocator", &hle_glslc_log_zero);
}

}  // namespace b2::hle
