#include "platform/settings.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <system_error>

namespace b2::platform {

namespace {

constexpr std::array<std::string_view, 12> kLanguages = {
    "ja", "en-US", "en-GB", "fr", "fr-CA", "de", "it", "es", "es-419", "ko", "zh-Hans", "zh-Hant"};

std::string_view trim(std::string_view s) {
    const auto is_space = [](char c) { return c == ' ' || c == '\t' || c == '\r'; };
    while (!s.empty() && is_space(s.front())) s.remove_prefix(1);
    while (!s.empty() && is_space(s.back())) s.remove_suffix(1);
    return s;
}

bool same_text(std::string_view a, std::string_view b) {
    return std::ranges::equal(a, b, [](unsigned char x, unsigned char y) { return std::tolower(x) == std::tolower(y); });
}

// Comments take whole lines, because folder names may contain ';' and '#'.
struct Line {
    std::string_view section;  // Set for "[section]"
    std::string_view key;      // Set for "key = value"
    std::string_view value;
};

Line split_line(std::string_view raw) {
    const std::string_view s = trim(raw);
    if (s.empty() || s.front() == ';' || s.front() == '#') return {};
    if (s.front() == '[' && s.back() == ']') return {.section = trim(s.substr(1, s.size() - 2)), .key = {}, .value = {}};
    const std::size_t eq = s.find('=');
    if (eq == std::string_view::npos) return {.section = {}, .key = s, .value = {}};
    return {.section = {}, .key = trim(s.substr(0, eq)), .value = trim(s.substr(eq + 1))};
}

// Calls fn(line, start, end) for every line; [start, end) leaves out the line break.
template <typename Fn>
void for_each_line(std::string_view text, Fn fn) {
    for (std::size_t start = 0; start < text.size();) {
        const std::size_t end = std::min(text.find('\n', start), text.size());
        fn(split_line(text.substr(start, end - start)), start, end);
        start = end + 1;
    }
}

template <typename T>
bool parse_number(std::string_view s, T min, T max, T& out) {
    T v{};
    const auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
    if (ec != std::errc{} || end != s.data() + s.size() || !(v >= min && v <= max)) return false;
    out = v;
    return true;
}

bool parse_switch(std::string_view s, bool& out) {
    const auto any_of = [&](std::initializer_list<std::string_view> words) {
        return std::ranges::any_of(words, [&](std::string_view w) { return same_text(s, w); });
    };
    if (any_of({"on", "yes", "true", "1"})) out = true;
    else if (any_of({"off", "no", "false", "0"})) out = false;
    else return false;
    return true;
}

// "1920x1080"
bool parse_size(std::string_view s, u32& w, u32& h) {
    const std::size_t x = s.find_first_of("xX");
    u32 pw = 0, ph = 0;
    if (x == std::string_view::npos || !parse_number<u32>(trim(s.substr(0, x)), 320, 16384, pw) ||
        !parse_number<u32>(trim(s.substr(x + 1)), 180, 16384, ph)) {
        return false;
    }
    w = pw;
    h = ph;
    return true;
}

bool parse_times(std::string_view s, u32& times) {  // "4x", or "original" for 1
    if (same_text(s, "original")) s = "1x";
    if (s.empty() || (s.back() != 'x' && s.back() != 'X')) return false;
    return parse_number<u32>(s.substr(0, s.size() - 1), 1, 1000, times);
}

// A brightness, or the word for the one that is not chosen here
bool parse_nits(std::string_view s, std::string_view automatic, u32& nits) {
    if (!same_text(s, automatic)) return parse_number<u32>(s, kLeastNits, kMostNits, nits);
    nits = 0;
    return true;
}

// False when the value makes no sense; `known` tells whether the setting exists.
bool apply_setting(Settings& s, std::string_view section, std::string_view key, std::string_view value, bool& known) {
    const auto is = [&](std::string_view sec, std::string_view k) { return same_text(section, sec) && same_text(key, k); };
    known = true;
    if (is("game", "main")) { s.main_file = value; return true; }
    if (is("game", "romfs")) { s.romfs_dir = value; return true; }
    if (is("game", "save")) { s.save_dir = value; return true; }
    if (is("game", "language")) {
        const auto it = std::ranges::find_if(kLanguages, [&](std::string_view l) { return same_text(l, value); });
        if (it == kLanguages.end()) return false;
        s.language = *it;
        return true;
    }
    if (is("video", "mode")) return parse_window_mode(value, s.window_mode);
    if (is("video", "resolution")) {
        if (!same_text(value, "auto")) return parse_size(value, s.resolution_width, s.resolution_height);
        s.resolution_width = s.resolution_height = 0;
        return true;
    }
    if (is("video", "aspect_ratio")) {
        const auto it = std::ranges::find_if(kAspectRatios, [&](const AspectRatio& r) { return same_text(r.name, value); });
        if (it == std::end(kAspectRatios)) return false;
        s.aspect_ratio = static_cast<u32>(it - kAspectRatios);
        return true;
    }
    if (is("video", "internal_resolution")) {
        u32 w = 1280, h = 720;
        if (!same_text(value, "original") && !parse_size(value, w, h)) return false;
        if (std::ranges::find(kInternalHeights, h) == std::end(kInternalHeights) || w * 9 != h * 16) return false;
        s.internal_height = h;
        return true;
    }
    if (is("video", "shadow_resolution")) {
        u32 times = 0;
        if (!parse_times(value, times) || times > kMaxShadowScale) return false;
        s.shadow_scale = times;
        return true;
    }
    if (is("video", "shadow_distance")) {
        u32 times = 0;
        if (!parse_times(value, times) || times > kMaxShadowDistance) return false;
        s.shadow_distance = times;
        return true;
    }
    if (is("video", "shadow_patches")) {
        const bool fixed = same_text(value, "fixed") || same_text(value, "removed");  // The second is what it was called at first
        if (!fixed && !same_text(value, "original")) return false;
        s.clean_shadows = fixed;
        return true;
    }
    if (is("video", "shadow_culling")) {
        const bool off = same_text(value, "off");
        if (!off && !same_text(value, "original")) return false;
        s.steady_shadows = off;
        return true;
    }
    if (is("video", "ambient_occlusion")) {
        if (same_text(value, "off")) s.ambient_occlusion = AmbientOcclusion::Off;
        else if (same_text(value, "xegtao")) s.ambient_occlusion = AmbientOcclusion::XeGtao;
        else if (same_text(value, "gtvbao")) s.ambient_occlusion = AmbientOcclusion::GtVbao;
        else return false;
        return true;
    }
    const auto choose = [&](const auto& names, auto& chosen) {
        const auto it = std::ranges::find_if(names, [&](std::string_view name) { return same_text(value, name); });
        if (it == std::end(names)) return false;
        chosen = static_cast<std::remove_cvref_t<decltype(chosen)>>(it - std::begin(names));
        return true;
    };
    if (is("video", "upscaler")) return choose(kUpscalers, s.upscaler);
    if (is("video", "upscaler_quality")) return choose(kUpscalerQualities, s.upscaler_quality);
    if (is("video", "dlss_model")) return choose(kDlssModels, s.dlss_model);
    if (is("video", "object_distance")) {
        u32 times = *std::rbegin(kObjectDistances);
        if (!same_text(value, "max") && !parse_times(value, times)) return false;
        if (std::ranges::find(kObjectDistances, times) == std::end(kObjectDistances)) return false;
        s.object_distance = times;
        return true;
    }
    if (is("video", "anisotropic_filtering")) {
        u32 times = 0;
        if (!parse_times(value, times) || std::ranges::find(kAnisotropies, times) == std::end(kAnisotropies)) return false;
        s.anisotropy = times;
        return true;
    }
    if (is("video", "texture_quality")) {
        const bool enhanced = same_text(value, "enhanced");
        if (!enhanced && !same_text(value, "original")) return false;
        s.sharper_textures = enhanced;
        return true;
    }
    if (is("video", "hud_quality")) {
        if (same_text(value, "original")) s.hud_quality = HudQuality::Original;
        else if (same_text(value, "smooth")) s.hud_quality = HudQuality::Smooth;
        else if (same_text(value, "enhanced")) s.hud_quality = HudQuality::Enhanced;
        else return false;
        return true;
    }
    if (is("video", "button_icons")) {
        if (same_text(value, "original")) s.button_icons = ButtonIcons::Original;
        else if (same_text(value, "auto")) s.button_icons = ButtonIcons::Auto;
        else if (same_text(value, "keyboard")) s.button_icons = ButtonIcons::Keyboard;
        else if (same_text(value, "playstation")) s.button_icons = ButtonIcons::PlayStation;
        else if (same_text(value, "xbox")) s.button_icons = ButtonIcons::Xbox;
        else return false;
        return true;
    }
    if (is("video", "texture_decoding")) {
        const bool gpu = same_text(value, "gpu");
        if (!gpu && !same_text(value, "cpu")) return false;
        s.gpu_texture_decoding = gpu;
        return true;
    }
    if (is("video", "frame_rate")) {
        u32 rate = kFrameRates[0];
        if (same_text(value, "unlimited")) rate = *std::rbegin(kFrameRates);
        else if (!same_text(value, "original") && !parse_number<u32>(value, 1, 1000, rate)) return false;
        if (std::ranges::find(kFrameRates, rate) == std::end(kFrameRates)) return false;
        s.frame_rate = rate;
        return true;
    }
    if (is("video", "cutscene_fps")) {
        const bool original = value == "30" || same_text(value, "original");
        if (!original && value != "60") return false;
        s.cutscenes_60fps = !original;
        return true;
    }
    if (is("video", "field_of_view")) {
        u32 degrees = kFieldsOfView[0];
        if (!same_text(value, "original") && !parse_number<u32>(value, 1, 180, degrees)) return false;
        if (std::ranges::find(kFieldsOfView, degrees) == std::end(kFieldsOfView)) return false;
        s.field_of_view = degrees;
        return true;
    }
    if (is("video", "monitor")) return parse_number<u32>(value, 1, 16, s.monitor);
    if (is("video", "vsync")) return parse_switch(value, s.vsync);
    if (is("video", "hdr")) {
        if (same_text(value, "off")) s.hdr = Hdr::Off;
        else if (same_text(value, "hdr10")) s.hdr = Hdr::Hdr10;
        else if (same_text(value, "scrgb")) s.hdr = Hdr::ScRgb;
        else return false;
        return true;
    }
    if (is("video", "hdr_peak_brightness")) return parse_nits(value, "auto", s.hdr_peak);
    if (is("video", "hdr_picture_brightness")) return parse_nits(value, "auto", s.hdr_picture);
    if (is("video", "hdr_hud_brightness")) return parse_nits(value, "picture", s.hdr_hud);
    if (is("video", "hdr_highlights")) {
        const bool detailed = same_text(value, "detailed");
        if (!detailed && !same_text(value, "original")) return false;
        s.hdr_highlights = detailed;
        return true;
    }
    if (is("video", "hdr_gamma")) {
        const bool srgb = same_text(value, "srgb");
        if (!srgb && value != "2.2") return false;
        s.hdr_srgb_gamma = srgb;
        return true;
    }
    if (is("audio", "volume")) return parse_number<u32>(value, 0, 100, s.volume);
    if (is("audio", "mute")) return parse_switch(value, s.mute);
    if (is("audio", "output")) {
        const auto it = std::ranges::find_if(kSoundOutputs, [&](const SoundOutput& o) { return same_text(o.name, value); });
        if (it == std::end(kSoundOutputs)) return false;
        s.sound_output = static_cast<u32>(it - kSoundOutputs);
        return true;
    }
    if (is("launcher", "ambience")) return parse_switch(value, s.launcher_ambience);
    if (is("launcher", "menu_sounds")) return parse_switch(value, s.launcher_menu_sounds);
    if (is("launcher", "borders")) return parse_switch(value, s.launcher_borders);
    if (is("log", "file")) return parse_switch(value, s.log);
    if (is("log", "performance")) return parse_switch(value, s.log_performance);
    if (is("log", "game_calls")) return parse_switch(value, s.log_game_calls);
    if (is("mouse", "speed")) return parse_number<float>(value, 0.1f, 20.0f, s.mouse_speed);
    if (is("mouse", "invert_y")) return parse_switch(value, s.invert_mouse_y);
    known = false;
    return false;
}

constexpr std::string_view kAboutResolution =
    "; What it is for depends on mode. window: the size of the window. fullscreen: the resolution the monitor changes to.\n"
    "; borderless: the monitor keeps its own, and this is only the size of the window after Alt+Enter.\n"
    "; auto is 1280x720 for the window and the own resolution of the monitor for fullscreen, or for example 1920x1080.\n"
    "; What the monitor cannot show counts as auto.\n";

constexpr std::string_view kAboutMouse = "; How fast the mouse turns the camera, 0.1 to 20. With 1, a tenth of a degree for each step the mouse counts.\n";

// Files of before 2026-12-25 have one resolution for the window and another for fullscreen. The one of their mode stays.
std::string with_one_resolution(std::string text) {
    std::string_view section, mode, window, screen;
    std::string out;
    std::size_t place = std::string::npos;
    bool done = false;
    for_each_line(text, [&](const Line& line, std::size_t start, std::size_t end) {
        if (!line.section.empty()) section = line.section;
        const auto is = [&](std::string_view key) { return same_text(section, "video") && same_text(line.key, key); };
        if (is("mode")) mode = line.value;
        done |= is("resolution");
        const std::string_view raw = std::string_view(text).substr(start, end - start + 1);
        if (is("window_size")) window = line.value;
        else if (is("fullscreen_size")) screen = line.value;
        else if (!raw.starts_with("; Resolution of the monitor in fullscreen mode:")) {
            out += raw;
            return;
        }
        place = std::min(place, out.size());
    });
    if (window.empty() && screen.empty()) return text;
    std::string_view kept = same_text(mode, "fullscreen") ? screen : window;
    if (kept.empty() || kept == "1280x720") kept = "auto";
    if (!done) out.insert(place, std::string(kAboutResolution) + "resolution = " + std::string(kept) + "\n");
    return out;
}

// Until 2026-12-28 the mouse had a sensitivity, with other steps: the same number would now be many times faster
std::string with_mouse_speed(std::string text) {
    std::string_view section;
    std::string out;
    std::size_t place = std::string::npos;
    bool done = false;
    for_each_line(text, [&](const Line& line, std::size_t start, std::size_t end) {
        if (!line.section.empty()) section = line.section;
        const bool mouse = same_text(section, "mouse");
        done |= mouse && same_text(line.key, "speed");
        const std::string_view raw = std::string_view(text).substr(start, end - start + 1);
        if (mouse && same_text(line.key, "sensitivity")) place = out.size();
        else if (!mouse || !raw.starts_with("; 0.1 to 20")) out += raw;
    });
    if (place == std::string::npos) return text;
    if (!done) out.insert(place, std::string(kAboutMouse) + "speed = 1.0\n");
    return out;
}

}  // namespace

bool parse_window_mode(std::string_view text, WindowMode& mode) {
    if (same_text(text, "window")) mode = WindowMode::Window;
    else if (same_text(text, "borderless")) mode = WindowMode::Borderless;
    else if (same_text(text, "fullscreen")) mode = WindowMode::Fullscreen;
    else return false;
    return true;
}

bool is_game_language(std::string_view code) {
    return std::ranges::find(kLanguages, code) != kLanguages.end();
}

std::string default_settings_text() {
    return std::string(R"(; Settings of the game and of its launcher. Changes take effect the next time the game starts.
; Delete this file to go back to the default values.

[game]
; Files of the game: "main" from the v1.2.0 update and the RomFS folder with the update applied
main =
romfs =
; Folder for the saved games
save =
; ja, en-US, en-GB, fr, fr-CA, de, it, es, es-419, ko, zh-Hans, zh-Hant
language = en-US

[video]
; window, borderless or fullscreen. Alt+Enter switches between the window and the full screen.
; borderless switches at once; fullscreen can take over a second when it changes the resolution of the monitor.
mode = window
)").append(kAboutResolution) + R"(resolution = auto
; Shape of the picture: original (16:9), 21:9, 32:9 or screen. The wider ones show more at the sides, with the
; interface in the middle and black bars beside the few recorded movies. screen takes the shape that the window or
; the monitor has when the game starts, up to 32:9. If something looks wrong, go back to original.
aspect_ratio = original
; Size the game draws at: original (1280x720), 1920x1080, 2560x1440, 2880x1620, 3840x2160, 5120x2880, 5760x3240
; or 7680x4320. The larger ones are sharper, but need a better graphics card. Above the size of the monitor the
; picture is reduced to it, which smooths the edges. With a wider aspect_ratio the height stays and the width grows.
; If something looks wrong, go back to original.
internal_resolution = original
; Draws the 3D scene smaller and makes the picture of internal_resolution out of the last ones, with smooth edges: off, dlss
; (only NVIDIA RTX), fsr or xess (most graphics cards). The launcher downloads the files that each one needs, which go in the
; folder upscalers next to this file. Without them the game is drawn as with off. If something looks wrong, go back to off.
upscaler = off
; How much smaller, on each side: native (as large as the picture, only for smooth edges), quality (1.5 times), balanced (1.7),
; performance (2) or ultra_performance (3).
upscaler_quality = quality
; What dlss makes the picture with: auto (NVIDIA chooses one for each upscaler_quality), j, k, l or m. l and m are sharper when
; things move, but take about twice as long as j and k, and more than that on cards older than the RTX 40.
dlss_model = auto
; Detail of the shadows: original, 2x, 3x, 4x, 5x, 6x, 7x or 8x. From 2x on, thin shadows far away flicker less.
; 8x takes 512 MB of the memory of the graphics card. If something looks wrong, go back to original.
shadow_resolution = original
; How far from the camera there are shadows of objects and characters: original, 2x, 3x or 4x. The same detail has to
; cover more ground, so the shadows get softer unless shadow_resolution is raised too, best to twice this number.
; If something looks wrong, go back to original.
shadow_distance = original
; Dark patches that blink on some roofs, sails and boats while the camera moves, because the game takes the surface itself
; for something in front of the sun: original or fixed. If something looks wrong, go back to original.
shadow_patches = original
; The game takes the shadows of all the objects of an area when the camera leaves it, which it can do just by going up:
; original or off. off keeps them all, wherever the camera is. It can need a little more of the computer. If something
; looks wrong, go back to original.
shadow_culling = original
; Soft shade in corners, in folds and where things touch, which the game only has where it is painted: off, xegtao or gtvbao.
; Both are for the light from all around, not for the sun. gtvbao lets more light through behind thin things, like railings
; and hair, and needs more than twice the time of the graphics card. If something looks wrong, go back to off.
ambient_occlusion = off
; How far objects and buildings keep their detail and small ones are still drawn: original, 2x, 4x, 8x or max.
; If something looks wrong, go back to original.
object_distance = original
; Anisotropic filtering, which keeps floors and walls sharp when seen from the side: original, 2x, 4x, 8x or 16x.
; If something looks wrong, go back to original.
anisotropic_filtering = original
; Textures of the world and the characters, which the game has for a 1280x720 screen: original or enhanced. enhanced draws
; those that are larger on the screen than they are with a sharper filter, so it is mostly seen in what is near the camera
; and with an internal_resolution above the original. It needs a little more of the graphics card. If something looks
; wrong, go back to original.
texture_quality = original
; Life bar, icons, menus and letters, which the game has for a 1280x720 screen: original, smooth or enhanced. smooth takes
; away the squares of some of them. enhanced also makes their pictures larger, with sharp contours, which is done by the
; graphics card in the first moments that each is on the screen and is only for an internal_resolution above the original.
; If something looks wrong, go back to original.
hud_quality = original
; Buttons that the game shows in its texts, menus and fights: original (those of the Switch), auto, keyboard, playstation or
; xbox. auto changes by itself to what was touched last: the keyboard and the mouse, or the controller. If something looks
; wrong, go back to original.
button_icons = original
; Pictures per second on the screen: original (60), 90, 120, 144, 165, 240, 360 or unlimited. The game keeps its 60 steps
; per second and with them its speed. The pictures between two steps show everything on its way from one to the other, so
; the screen is up to one step behind. Interface, sparks and smoke stay at 60, and cutscenes only get more with
; cutscene_fps = 60. With vsync on there are never more than the monitor can show. If something looks wrong, go back to
; original.
frame_rate = original
; Pictures per second of the cutscenes: original (30) or 60. With 60 they also get the ones that frame_rate adds, so they
; have as many as while playing. The few that are recorded movies stay at 30. If something looks wrong, go back to original.
cutscene_fps = original
; Field of view while playing, in degrees from top to bottom: original (50), 55, 60, 65 or 70. The larger ones show
; more around the character. Cutscenes and menus keep their own. If something looks wrong, go back to original.
field_of_view = original
; 1 is the main monitor
monitor = 1
; off lowers the delay a little, but the picture may tear
vsync = on
; More brightness than white for what shines, on a screen with HDR: off, hdr10 or scrgb. It takes HDR turned on in the display
; settings of Windows, and without it the picture is the one of off. The two only differ in how Windows gets the picture:
; hdr10 is the one of games and movies, and scrgb is for when it does not work. If something looks wrong, go back to off.
hdr = off
; The rest is only for hdr10 and scrgb, in nits, the unit of the brightness of a screen: from 80 to 10000.
; The brightest that the screen can show. auto is what the screen says to Windows, which is not always right.
hdr_peak_brightness = auto
; White in the picture, and everything darker with it. auto is the brightness of the other programs, which is the slider for
; SDR content in the display settings of Windows. What shines gets the room between this and the peak.
hdr_picture_brightness = auto
; White in the life bar, the menus and the letters. picture is the same as in the picture.
hdr_hud_brightness = picture
; How the values of the picture become light: 2.2, as on the screens the game was made for, or srgb, as Windows shows the other
; programs while HDR is on. They differ mostly in the dark tones, which srgb makes a little lighter.
hdr_gamma = 2.2
; The sun, fire and other things brighter than white. With original they are cut at white before the light around them is added,
; as the game does. With detailed they keep their shapes and colors. The graphics card needs more time and more memory for it,
; about 1.5 GB with an internal_resolution of 7680x4320 and 0.4 GB with 3840x2160. If something looks wrong, go back to original.
hdr_highlights = original
; Who decodes the textures that a graphics card of a PC cannot read as they are: cpu or gpu. The picture is the same with
; both. With gpu the screen stays black for less time when an area loads, most of all with a CPU of few cores. An old or
; integrated graphics card can take longer than the CPU. If something looks wrong, go back to cpu.
texture_decoding = cpu

[audio]
; 0 to 100
volume = 100
mute = off
; The speakers the game mixes its sound for: original (5.1), windows, mono, stereo, 2.1, 4.0 or 7.1. windows takes those
; that are chosen in the sound settings of Windows. With more speakers than Windows has, the sound is put together again
; for the ones it has. If something sounds wrong, go back to original.
output = original

[mouse]
)" + std::string(kAboutMouse) + R"(speed = 1.0
invert_y = off

[launcher]
; Sounds of the launcher: the quiet one behind its menus, and those of moving and choosing. Both follow volume and mute.
ambience = on
menu_sounds = on
; off hides the title bar and the borders of its window, which is then moved by dragging any free place in it
borders = on

[log]
; With file = on, the launcher keeps what the game writes in b2recomp.log, which helps to find out what went wrong.
; Each start of the game begins the file again. Errors are always in it.
file = on
; Pictures per second and the work behind them, every 100 pictures
performance = on
; What the game asks the system for: files, memory, threads and sound
game_calls = on
)";
}

Settings parse_settings(std::string_view text, std::vector<std::string>& problems) {
    constexpr std::string_view kUtf8Bom = "\xEF\xBB\xBF";  // Some editors add it
    if (text.starts_with(kUtf8Bom)) text.remove_prefix(kUtf8Bom.size());
    Settings s;
    std::string_view section;
    for_each_line(text, [&](const Line& line, std::size_t, std::size_t) {
        if (!line.section.empty()) section = line.section;
        if (line.key.empty()) return;
        bool known = false;
        if (apply_setting(s, section, line.key, line.value, known)) return;
        const std::string name = "[" + std::string(section) + "] " + std::string(line.key);
        problems.push_back(known ? name + ": \"" + std::string(line.value) + "\" is not valid, using the default"
                                 : name + ": unknown setting");
    });
    return s;
}

std::string with_setting(std::string text, std::string_view section, std::string_view key, std::string_view value) {
    const std::string new_line = std::string(key) + " = " + std::string(value);
    bool inside = false, replaced = false;
    std::size_t section_end = std::string::npos;  // End of the last used line of the section
    std::size_t from = 0, to = 0;
    for_each_line(text, [&](const Line& line, std::size_t start, std::size_t end) {
        if (!line.section.empty()) inside = same_text(line.section, section);
        if (!inside) return;
        if (!line.section.empty() || !line.key.empty()) section_end = end;
        if (same_text(line.key, key)) {  // The last one counts, as in parse_settings
            replaced = true;
            from = start;
            to = end;
        }
    });
    if (replaced) return text.replace(from, to - from, new_line);
    if (section_end != std::string::npos) return text.insert(section_end, "\n" + new_line);
    if (!text.empty() && text.back() != '\n') text += '\n';
    return text + "\n[" + std::string(section) + "]\n" + new_line + "\n";
}

SettingsFile::SettingsFile(std::filesystem::path path) : path_(std::move(path)) {
    std::error_code ec;
    if (std::filesystem::exists(path_, ec)) {
        std::ifstream in(path_, std::ios::binary);
        text_.assign(std::istreambuf_iterator<char>(in), {});
        writable_ = in.good() || in.eof();
        std::erase(text_, '\r');  // save() writes them again
        const std::string as_read = text_;
        text_ = with_mouse_speed(with_one_resolution(std::move(text_)));
        changed_ = text_ != as_read;
    } else {
        text_ = default_settings_text();
        changed_ = true;
    }
    if (!writable_) std::fprintf(stderr, "[b2_settings] WARNING: could not read %s\n", path_.string().c_str());
    std::vector<std::string> problems;
    values_ = parse_settings(text_, problems);
    for (const auto& p : problems) std::fprintf(stderr, "[b2_settings] WARNING: %s\n", p.c_str());
}

std::filesystem::path SettingsFile::resolve(const std::string& written) const {
    if (written.empty()) return {};
    return (path_.parent_path() / written).lexically_normal();
}

void SettingsFile::set(std::string_view section, std::string_view key, std::string_view value) {
    text_ = with_setting(std::move(text_), section, key, value);
    std::vector<std::string> problems;
    values_ = parse_settings(text_, problems);
    changed_ = true;
}

bool SettingsFile::save() {
    if (!changed_) return true;
    if (!writable_) return false;
    // Written aside first, so that a failure cannot leave half a file
    std::filesystem::path temp = path_;
    temp += ".tmp";
    std::ofstream out(temp, std::ios::trunc);  // Text mode: line breaks as Windows editors expect them
    out << text_;
    out.close();
    std::error_code ec;
    if (out) std::filesystem::rename(temp, path_, ec);
    if (!out || ec) {
        std::fprintf(stderr, "[b2_settings] WARNING: could not write %s\n", path_.string().c_str());
        std::filesystem::remove(temp, ec);
        return false;
    }
    changed_ = false;
    return true;
}

}  // namespace b2::platform
