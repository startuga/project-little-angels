#pragma once

#include "common/types.hpp"

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace b2::platform {

enum class WindowMode { Window, Borderless, Fullscreen };
enum class HudQuality { Original, Smooth, Enhanced };
enum class AmbientOcclusion { Off, XeGtao, GtVbao };
enum class Upscaler { Off, Dlss, Fsr, Xess };  // From NVIDIA, AMD and Intel
enum class UpscalerQuality { NativeAa, Quality, Balanced, Performance, UltraPerformance };
enum class DlssModel { Automatic, J, K, L, M };  // The names are from NVIDIA
enum class Hdr { Off, Hdr10, ScRgb };  // The last two are the two ways in which Windows takes a picture with more brightness than white
enum class ButtonIcons { Original, Auto, Keyboard, PlayStation, Xbox };  // Auto: those of what was touched last

struct AspectRatio {
    std::string_view name, label;  // In the settings file and in the menus
    u32 width, height;             // 0 = that of the window or screen
};
inline constexpr AspectRatio kAspectRatios[] = {
    {"original", "Original (16:9)", 16, 9}, {"21:9", "21:9", 64, 27}, {"32:9", "32:9", 32, 9}, {"screen", "Same as the Screen", 0, 0}};
struct SoundOutput {
    std::string_view name, label;
    u32 channels;  // For which the game mixes its sound. 0 = as many as Windows plays.
};
inline constexpr SoundOutput kSoundOutputs[] = {{"original", "Original (5.1)", 6}, {"windows", "Same as Windows", 0}, {"mono", "Mono", 1}, {"stereo", "Stereo", 2},
                                                {"2.1", "2.1", 3}, {"4.0", "4.0", 4}, {"7.1", "7.1", 8}};
// Heights the game can draw at. The first one is the original. The width is that of 16:9, and more with other shapes.
inline constexpr u32 kInternalHeights[] = {720, 1080, 1440, 1620, 2160, 2880, 3240, 4320};
// As they are in the settings file
inline constexpr std::string_view kUpscalers[] = {"off", "dlss", "fsr", "xess"};
inline constexpr std::string_view kUpscalerQualities[] = {"native", "quality", "balanced", "performance", "ultra_performance"};
inline constexpr std::string_view kDlssModels[] = {"auto", "j", "k", "l", "m"};
inline constexpr std::string_view kUpscalerFolder = "upscalers";  // Next to the settings file, for what the launcher downloads
inline constexpr u32 kWindowWidth = 1280, kWindowHeight = 720;  // Unless another resolution is chosen for it
inline constexpr u32 kShadowSize = 1024, kMaxShadowScale = 8;  // From the original size of the shadows to 8K
inline constexpr u32 kMaxShadowDistance = 4;                    // Times the original
inline constexpr u32 kObjectDistances[] = {1, 2, 4, 8, 1000};  // Times the original. The last one, "max", is as good as no limit.
inline constexpr u32 kAnisotropies[] = {1, 2, 4, 8, 16};
inline constexpr u32 kFrameRates[] = {60, 90, 120, 144, 165, 240, 360, 0};  // The last one is as many as the graphics card can draw
inline constexpr u32 kFieldsOfView[] = {50, 55, 60, 65, 70};  // Degrees from top to bottom
inline constexpr u32 kLeastNits = 80, kMostNits = 10000;  // Of what can be chosen for HDR. A nit is the unit of the brightness of a screen.

// What the user can change in the settings file. The defaults keep the game as it is on the console.
struct Settings {
    std::string main_file;  // Empty until the game files are known
    std::string romfs_dir;
    std::string save_dir;
    std::string language = "en-US";

    WindowMode window_mode = WindowMode::Window;
    u32 resolution_width = 0;  // Of the window, or of the monitor in fullscreen mode. 0 = automatic.
    u32 resolution_height = 0;
    u32 aspect_ratio = 0;  // Which one of kAspectRatios
    u32 internal_height = kInternalHeights[0];
    u32 shadow_scale = 1;  // Times the original
    u32 shadow_distance = 1;
    bool clean_shadows = false;  // Without the patches of shadow that some surfaces make on themselves
    bool steady_shadows = false;  // Objects keep their shadow wherever the camera is
    AmbientOcclusion ambient_occlusion = AmbientOcclusion::Off;  // The game has none
    Upscaler upscaler = Upscaler::Off;
    UpscalerQuality upscaler_quality = UpscalerQuality::Quality;
    DlssModel dlss_model = DlssModel::Automatic;
    u32 object_distance = kObjectDistances[0];
    u32 anisotropy = kAnisotropies[0];
    bool sharper_textures = false;
    HudQuality hud_quality = HudQuality::Original;
    ButtonIcons button_icons = ButtonIcons::Original;
    u32 frame_rate = kFrameRates[0];
    bool cutscenes_60fps = false;  // The original draws them at 30
    u32 field_of_view = kFieldsOfView[0];
    u32 monitor = 1;  // 1 = main monitor
    bool vsync = true;
    Hdr hdr = Hdr::Off;
    u32 hdr_peak = 0;     // The brightest that the screen can show, in nits. 0 = what Windows says.
    u32 hdr_picture = 0;  // White of the picture, in nits. 0 = that of the other programs.
    u32 hdr_hud = 0;      // White of the HUD, in nits. 0 = that of the picture.
    bool hdr_srgb_gamma = false;  // As Windows shows the other programs in HDR, and not 2.2 as a TV
    bool hdr_highlights = false;  // What is brighter than white keeps its shapes also in the 3D scene, and not only its light
    bool gpu_texture_decoding = false;

    u32 volume = 100;  // Percent
    bool mute = false;
    float loudness() const { return mute ? 0.0f : static_cast<float>(volume) / 100.0f; }  // From 0 to 1
    u32 sound_output = 0;  // Which one of kSoundOutputs
    bool launcher_ambience = true;  // The launcher has its own sounds. They follow the volume too.
    bool launcher_menu_sounds = true;
    bool launcher_borders = true;

    bool log = true;  // Whether the launcher keeps what the game writes, in a file. The next two are part of it.
    bool log_performance = true;
    bool log_game_calls = true;

    float mouse_speed = 1.0f;  // Tenths of a degree for each step of the mouse
    bool invert_mouse_y = false;

    bool operator==(const Settings&) const = default;
};

bool parse_window_mode(std::string_view text, WindowMode& mode);  // "window", "borderless" or "fullscreen"
bool is_game_language(std::string_view code);

// The file written on the first start: every setting with its default value and an explanation.
std::string default_settings_text();

// Values that make no sense keep their default and add a line to `problems`.
Settings parse_settings(std::string_view text, std::vector<std::string>& problems);

// Changes one value and leaves the rest of the text, comments included, as the user wrote it.
std::string with_setting(std::string text, std::string_view section, std::string_view key, std::string_view value);

class SettingsFile {
public:
    // Reads the file, or starts from the default text when there is none yet.
    explicit SettingsFile(std::filesystem::path path);

    const Settings& values() const { return values_; }
    const std::filesystem::path& path() const { return path_; }
    // Paths in the file may be relative to the folder it is in.
    std::filesystem::path resolve(const std::string& written) const;

    void set(std::string_view section, std::string_view key, std::string_view value);
    bool save();  // Only writes when something changed or the file is new. False when it could not.

private:
    std::filesystem::path path_;
    std::string text_;
    Settings values_;
    bool changed_ = false;
    bool writable_ = true;  // False when the file exists but could not be read, so that it is never replaced
};

}  // namespace b2::platform
