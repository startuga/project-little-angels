#pragma once

#include "common/types.hpp"
#include "runtime/cpu_context.hpp"

#include <string>

namespace b2::gfx {

struct NvnBackendConfig {
    u32 window_width = 1280;
    u32 window_height = 720;
    bool headless = false;
    bool uncapped = false;      // disable 60.000 Hz frame pacer (benchmarks)
    bool vk_validation = false;
    u64 max_frames = 0;         // 0 = unlimited
    u32 vsync_ms = 0;           // optional headless frame pacing
    std::string screenshot_dir; // optional PNG frame dump directory
    std::string dump_gfx_dir;   // optional shader recon dump directory
};

// Global configuration set by b2_runner CLI before nnMain() starts.
NvnBackendConfig& nvn_config();

// Resolve any NVN function name to its real Vulkan 1.3 HLE handler (or nullptr if not handled).
using NvnHleFn = void (*)(b2::rt::CpuContext&);
NvnHleFn nvn_resolve_proc(const std::string& name);

// Clean shutdown hook (safe to call even if never initialized).
void nvn_shutdown();

// Telemetry counters for summary output.
u64 nvn_get_frame_count();
u64 nvn_get_draw_count();
u64 nvn_get_shader_count();

}  // namespace b2::gfx
