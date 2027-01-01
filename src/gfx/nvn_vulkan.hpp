#pragma once

#include "common/types.hpp"
#include "platform/settings.hpp"
#include "runtime/cpu_context.hpp"

#include <filesystem>
#include <functional>
#include <string>

namespace b2::gfx {

inline constexpr u32 kGameFrameRate = 60;

struct NvnBackendConfig {
    b2::platform::WindowMode window_mode = b2::platform::WindowMode::Window;
    u32 width = 0;              // Of the window, or of the monitor in fullscreen mode; 0 = automatic
    u32 height = 0;
    u32 monitor = 1;            // 1 = main monitor
    bool vsync = true;
    b2::platform::Hdr hdr = b2::platform::Hdr::Off;  // What is brighter than white stays so, on a screen with HDR
    u32 hdr_peak = 0;           // Nits of the brightest that the screen can show, 0 = what Windows says
    u32 hdr_picture = 0;        // Nits of white in the picture, 0 = that of the other programs
    u32 hdr_hud = 0;            // Nits of white in the HUD, 0 = that of the picture
    bool hdr_srgb_gamma = false;  // As Windows shows the other programs in HDR, and not 2.2 as a TV
    bool hdr_highlights = false;  // With HDR, the 3D scene also keeps what is brighter than white, and not only the picture made of it
    u32 internal_height = 720;  // The game draws at 1280x720; more is sharper
    u32 shape_width = 16;       // Shape of the picture, from 16:9 to 32:9; 0 = that of the window or screen
    u32 shape_height = 9;
    u32 shadow_scale = 1;       // Times the size of the shadows of the game
    bool clean_shadows = false;  // Surfaces almost in line with the light of the sun make no shadow on themselves
    u32 anisotropy = 1;         // Anisotropic filtering of the textures of the world, up to 16; 1 keeps the one of the game
    b2::platform::Upscaler upscaler = b2::platform::Upscaler::Off;  // Draws the 3D scene smaller, or as it is, and makes the picture out of the last ones
    b2::platform::UpscalerQuality upscaler_quality = b2::platform::UpscalerQuality::Quality;
    b2::platform::DlssModel dlss_model = b2::platform::DlssModel::Automatic;
    std::filesystem::path upscaler_folder;  // With the files of its library
    b2::platform::AmbientOcclusion ambient_occlusion = b2::platform::AmbientOcclusion::Off;  // The shade that things make where they are close together
    b2::platform::HudQuality hud_quality = b2::platform::HudQuality::Original;
    b2::platform::ButtonIcons button_icons = b2::platform::ButtonIcons::Original;  // Pictures of buttons that the game shows
    bool sharper_textures = false;  // Textures of the world that are drawn larger than they are get a better filter than the one of the card
    bool gpu_texture_decoding = false;  // ASTC textures are decoded by the graphics card, not by the CPU
    u32 frame_rate = kGameFrameRate;  // Pictures per second on the screen, or 0 for as many as possible. The game stays at 60.
    b2::platform::SettingsFile* settings = nullptr;  // With it, a menu over the game can change the options while it runs
    std::function<bool()> copy_save;                 // Before the first cheat of that menu
    bool log_performance = true;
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
