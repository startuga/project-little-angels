#include "platform/options.hpp"

#include <algorithm>
#include <charconv>
#include <iterator>

namespace b2::platform {

namespace {

std::string written(ScreenSize s) { return std::to_string(s.width) + "x" + std::to_string(s.height); }
std::string shown(ScreenSize s) { return std::to_string(s.width) + " x " + std::to_string(s.height); }

std::string written(float v) {
    char text[32];
    const auto end = std::to_chars(text, std::end(text), v).ptr;
    return {text, end};
}

bool is_wide(ScreenSize s) {  // 16:9, the shape of the picture of the game, or from 21:9 on; 1366x768 counts too
    const float shape = static_cast<float>(s.width) / static_cast<float>(s.height);
    return (shape > 1.76f && shape < 1.79f) || shape > 2.3f;
}

// What the one resolution can be in this mode. One that this mode cannot use stays in the settings for the others, and here
// it counts as automatic, as in the game.
std::vector<Choice> resolutions(const Settings& s, ScreenSize desktop, const std::vector<ScreenSize>& modes) {
    const ScreenSize wanted{s.resolution_width, s.resolution_height};
    if (s.window_mode == WindowMode::Borderless) return {{wanted.width == 0 ? "auto" : written(wanted), shown(desktop)}};
    const bool window = s.window_mode == WindowMode::Window;
    std::vector<ScreenSize> sizes;
    if (window) {
        for (const ScreenSize size : {ScreenSize{1280, 720}, {1600, 900}, {1920, 1080}, {2560, 1440}, {3200, 1800}, {3840, 2160},
                                      {1720, 720}, {2560, 1080}, {3440, 1440}, {3840, 1080}, {5120, 1440}, wanted}) {  // The second line is for wider pictures
            if (size.width != 0 && size.width <= desktop.width && size.height <= desktop.height) sizes.push_back(size);
        }
    } else {
        std::ranges::copy_if(modes, std::back_inserter(sizes), [&](ScreenSize m) { return m == wanted || (m.height >= 720 && is_wide(m)); });
    }
    std::ranges::sort(sizes);
    const auto repeated = std::ranges::unique(sizes);
    sizes.erase(repeated.begin(), repeated.end());
    std::vector<Choice> out = {{"auto", "Automatic (" + shown(window ? ScreenSize{kWindowWidth, kWindowHeight} : desktop) + ")"}};
    for (const ScreenSize size : sizes) out.push_back({written(size), shown(size)});
    return out;
}

}  // namespace

std::vector<Option> list_options(const Settings& s, u32 monitors, ScreenSize desktop, const std::vector<ScreenSize>& modes) {
    std::vector<Option> out;
    Category category = Category::Display;  // Of what is added
    const auto add = [&](std::string_view section, std::string_view key, std::string_view label, std::string_view help,
                         std::vector<Choice> choices, std::string_view current) {
        const auto it = std::ranges::find(choices, current, &Choice::value);
        const usize index = it == choices.end() ? 0 : static_cast<usize>(it - choices.begin());
        out.push_back({category, section, key, label, help, std::move(choices), index});
    };
    const std::vector<Choice> on_off = {{"on", "On"}, {"off", "Off"}};
    const auto as_switch = [](bool on) { return on ? "on" : "off"; };

    constexpr std::string_view kModes[] = {"window", "borderless", "fullscreen"};
    add("video", "mode", "Screen Mode", "Alt+Enter switches between the window and the full screen while playing.",
        {{"window", "Window"}, {"borderless", "Borderless"}, {"fullscreen", "Fullscreen"}}, kModes[static_cast<usize>(s.window_mode)]);

    constexpr std::string_view kResolutionHelp[] = {"Size of the window.", "Borderless always has the resolution of the monitor.",
                                                    "The monitor changes to it while playing. Automatic keeps the one it has."};
    add("video", "resolution", "Resolution", kResolutionHelp[static_cast<usize>(s.window_mode)], resolutions(s, desktop, modes),
        written({s.resolution_width, s.resolution_height}));

    std::vector<Choice> monitor_choices;
    for (u32 i = 1; i <= std::max(monitors, s.monitor); ++i) monitor_choices.push_back({std::to_string(i), i == 1 ? "1 (main)" : std::to_string(i)});
    add("video", "monitor", "Monitor", "Where the game appears.", std::move(monitor_choices), std::to_string(s.monitor));
    std::vector<Choice> shapes;
    for (const AspectRatio& r : kAspectRatios) shapes.push_back({std::string(r.name), std::string(r.label)});
    add("video", "aspect_ratio", "Aspect Ratio", "Wider pictures show more at the sides. If something looks wrong, go back to Original.",
        std::move(shapes), kAspectRatios[s.aspect_ratio].name);
    std::vector<Choice> views;
    for (const u32 v : kFieldsOfView) {
        const std::string degrees = std::to_string(v);
        if (v == kFieldsOfView[0]) views.push_back({"original", "Original (" + degrees + "°)"});
        else views.push_back({degrees, degrees + "°"});
    }
    add("video", "field_of_view", "Field of View", "Shows more around the character while playing. If something looks wrong, go back to Original.",
        std::move(views), s.field_of_view == kFieldsOfView[0] ? "original" : std::to_string(s.field_of_view));
    const auto as_rate = [](u32 v) { return v == kFrameRates[0] ? std::string("original") : v == 0 ? std::string("unlimited") : std::to_string(v); };
    std::vector<Choice> rates;
    for (const u32 v : kFrameRates) rates.push_back({as_rate(v), std::to_string(v) + " fps"});
    rates.front().label = "Original (60 fps)";
    rates.back().label = "Unlimited";
    add("video", "frame_rate", "Frame Rate", "Smoother movement while playing. If something looks wrong, go back to Original.", std::move(rates), as_rate(s.frame_rate));
    add("video", "cutscene_fps", "Cutscene Frame Rate", "Recorded movies always stay at 30 fps. If something looks wrong, go back to Original.",
        {{"original", "Original (30 fps)"}, {"60", "Same as Gameplay"}}, s.cutscenes_60fps ? "60" : "original");  // frame_rate adds to the 60 here too
    add("video", "vsync", "V-Sync", "Off lowers the delay a little, but the picture may tear.", on_off, as_switch(s.vsync));

    category = Category::Graphics;
    std::vector<Choice> internal;
    for (const u32 h : kInternalHeights) {
        const ScreenSize size{h * 16 / 9, h};
        const std::string label = std::to_string(size.width) + " x " + std::to_string(size.height);
        if (h == kInternalHeights[0]) internal.push_back({"original", "Original (" + label + ")"});
        else internal.push_back({written(size), label});
    }
    add("video", "internal_resolution", "Internal Resolution", "Size the game draws at. If something looks wrong, go back to Original.",
        std::move(internal), s.internal_height == kInternalHeights[0] ? "original" : written({s.internal_height * 16 / 9, s.internal_height}));

    constexpr std::string_view kUpscalerHelp[] = {"Smooth edges in the 3D scene, made out of the last pictures. Each one needs a download.",
                                                  "From NVIDIA, only for its RTX cards. If something looks wrong, go back to Off.",
                                                  "From AMD, for most graphics cards. If something looks wrong, go back to Off.",
                                                  "From Intel, for most graphics cards. If something looks wrong, go back to Off."};
    add("video", "upscaler", "Upscaler", kUpscalerHelp[static_cast<usize>(s.upscaler)],
        {{"off", "Off"}, {"dlss", "NVIDIA DLSS"}, {"fsr", "AMD FSR"}, {"xess", "Intel XeSS"}}, kUpscalers[static_cast<usize>(s.upscaler)]);
    constexpr std::string_view kSizeHelp[] = {"The 3D scene is as large as Internal Resolution. The best picture, and the slowest.",
                                              "The 3D scene is drawn 1.5 times smaller on each side than Internal Resolution.",
                                              "The 3D scene is drawn 1.7 times smaller on each side than Internal Resolution.",
                                              "The 3D scene is drawn 2 times smaller on each side than Internal Resolution.",
                                              "The 3D scene is drawn 3 times smaller on each side than Internal Resolution."};
    add("video", "upscaler_quality", "Upscaler Quality", kSizeHelp[static_cast<usize>(s.upscaler_quality)],
        {{"native", "Native AA"}, {"quality", "Quality"}, {"balanced", "Balanced"}, {"performance", "Performance"}, {"ultra_performance", "Ultra Performance"}},
        kUpscalerQualities[static_cast<usize>(s.upscaler_quality)]);
    constexpr std::string_view kModelHelp[] = {"NVIDIA chooses: K, but M with Performance and L with Ultra Performance.",
                                               "As fast as K. What moves may leave less of a trace, but thin lines flicker more.",
                                               "As fast as J, and steadier. The one of Automatic for Native AA, Quality and Balanced.",
                                               "The sharpest when things move, but slower than the others. Best on an RTX 40 or newer.",
                                               "Almost as sharp as L when things move, and a little faster. Best on an RTX 40 or newer."};
    add("video", "dlss_model", "DLSS Model", kModelHelp[static_cast<usize>(s.dlss_model)], {{"auto", "Automatic"}, {"j", "J"}, {"k", "K"}, {"l", "L"}, {"m", "M"}},
        kDlssModels[static_cast<usize>(s.dlss_model)]);
    const auto as_times = [](u32 v) { return v == 1 ? std::string("original") : std::to_string(v) + "x"; };
    add("video", "texture_quality", "Texture Quality", s.sharper_textures ? "Sharper up close, with a higher Internal Resolution. If it looks wrong, go back to Original."
                                                                               : "The textures of the world and the characters as the game has them, made for 1280 x 720.",
        {{"original", "Original"}, {"enhanced", "Enhanced"}}, s.sharper_textures ? "enhanced" : "original");
    std::vector<Choice> filters;
    for (const u32 v : kAnisotropies) filters.push_back({as_times(v), v == 1 ? "Original" : as_times(v)});
    add("video", "anisotropic_filtering", "Anisotropic Filtering", "Keeps floors and walls sharp in the distance. If something looks wrong, go back to Original.",
        std::move(filters), as_times(s.anisotropy));
    const auto as_distance = [&](u32 v) { return v == *std::rbegin(kObjectDistances) ? std::string("max") : as_times(v); };
    std::vector<Choice> distances;
    for (const u32 v : kObjectDistances) distances.push_back({as_distance(v), v == 1 ? "Original" : as_distance(v)});
    distances.back().label = "Maximum";
    add("video", "object_distance", "Object Distance", "Objects keep their detail farther away. If something looks wrong, go back to Original.",
        std::move(distances), as_distance(s.object_distance));
    add("video", "texture_decoding", "Texture Decoding", s.gpu_texture_decoding ? "Areas load a little faster. If something looks wrong, go back to CPU."
                                                                                 : "The picture is the same with both. With GPU areas load a little faster.",
        {{"cpu", "CPU"}, {"gpu", "GPU"}}, s.gpu_texture_decoding ? "gpu" : "cpu");

    category = Category::Shadows;
    std::vector<Choice> shadows;
    for (u32 i = 1; i <= kMaxShadowScale; ++i) {
        shadows.push_back({as_times(i), (i == 1 ? "Original" : as_times(i)) + " (" + std::to_string(kShadowSize * i) + ")"});
    }
    add("video", "shadow_resolution", "Shadow Resolution", "More detail and less flicker in the shadows. If something looks wrong, go back to Original.",
        std::move(shadows), as_times(s.shadow_scale));
    std::vector<Choice> reaches;
    for (u32 i = 1; i <= kMaxShadowDistance; ++i) reaches.push_back({as_times(i), i == 1 ? "Original" : as_times(i)});
    add("video", "shadow_distance", "Shadow Distance", "Shadows farther away. Raise Shadow Resolution to twice as much, or they get softer.",
        std::move(reaches), as_times(s.shadow_distance));
    add("video", "shadow_patches", "Shadow Patches", s.clean_shadows ? "No dark patches that blink on roofs and boats. If it looks wrong, go back to Original."
                                                                          : "Some roofs and boats have dark patches that blink while the camera moves, as in the game.",
        {{"original", "Original"}, {"fixed", "Fixed"}}, s.clean_shadows ? "fixed" : "original");
    add("video", "shadow_culling", "Shadow Culling", s.steady_shadows ? "Objects keep their shadow wherever the camera is. If it looks wrong, go back to Original."
                                                                           : "The shadows of a whole area disappear when the camera leaves it, also by going up.",
        {{"original", "Original"}, {"off", "Off"}}, s.steady_shadows ? "off" : "original");
    constexpr std::string_view kShades[] = {"off", "xegtao", "gtvbao"};
    constexpr std::string_view kShadesHelp[] = {"Corners, folds and things that touch only have the shade that is painted on them, as in the game.",
                                                "Soft shade in corners, in folds and where things touch. If something looks wrong, go back to Off.",
                                                "The same, with more light behind thin things. It needs more of the graphics card."};
    add("video", "ambient_occlusion", "Ambient Occlusion", kShadesHelp[static_cast<usize>(s.ambient_occlusion)],
        {{"off", "Off"}, {"xegtao", "XeGTAO"}, {"gtvbao", "GTVBAO"}}, kShades[static_cast<usize>(s.ambient_occlusion)]);

    category = Category::Hdr;
    constexpr std::string_view kHdr[] = {"off", "hdr10", "scrgb"};
    add("video", "hdr", "HDR", s.hdr != Hdr::Off ? "Needs HDR turned on in the display settings of Windows, or nothing changes."
                                               : "What shines gets brighter than white, on a screen with HDR.",
        {{"off", "Off"}, {"hdr10", "HDR10"}, {"scrgb", "scRGB"}}, kHdr[static_cast<usize>(s.hdr)]);
    const auto add_nits = [&](std::string_view key, std::string_view label, std::string_view help, const Choice& automatic, std::vector<u32> nits, u32 now) {
        const std::string current = now == 0 ? automatic.value : std::to_string(now);
        std::vector<Choice> choices = {automatic};
        if (now != 0) nits.push_back(now);
        std::ranges::sort(nits);
        nits.erase(std::ranges::unique(nits).begin(), nits.end());
        for (const u32 v : nits) choices.push_back({std::to_string(v), std::to_string(v) + " nits"});
        add("video", key, label, help, std::move(choices), current);
    };
    add_nits("hdr_peak_brightness", "HDR Peak Brightness", "The brightest the screen can show. Automatic is what the screen says to Windows.", {"auto", "Automatic"},
             {400, 500, 600, 700, 800, 1000, 1200, 1400, 1600, 2000, 3000, 4000}, s.hdr_peak);
    const std::vector<u32> whites = {80, 100, 120, 140, 160, 180, 203, 220, 250, 300, 350, 400, 450, 500};
    add_nits("hdr_picture_brightness", "HDR Picture Brightness", "How bright white is. Automatic is the SDR brightness of the display settings of Windows.", {"auto", "Automatic"},
             whites, s.hdr_picture);
    add_nits("hdr_hud_brightness", "HDR HUD Brightness", "How bright white is in the life bar, the menus and the letters.", {"picture", "Same as the Picture"}, whites, s.hdr_hud);
    add("video", "hdr_gamma", "HDR Gamma", "2.2 is what the game was made for. sRGB makes the darkest tones a little lighter.",
        {{"2.2", "2.2 (TV)"}, {"srgb", "sRGB (Windows)"}}, s.hdr_srgb_gamma ? "srgb" : "2.2");
    add("video", "hdr_highlights", "HDR Highlights",
        s.hdr_highlights ? "Shapes and colors inside the sun, fire and shine. If it looks wrong, go back to Original."
                         : "More Detail: shapes and colors inside the sun, fire and shine. Slower, needs more memory.",
        {{"original", "Original"}, {"detailed", "More Detail"}}, s.hdr_highlights ? "detailed" : "original");

    category = Category::Interface;
    constexpr std::string_view kQualities[] = {"original", "smooth", "enhanced"};
    constexpr std::string_view kQualityHelp[] = {"The life bar, icons, menus and letters as the game has them, made for 1280 x 720.",
                                                 "No more squares in the pictures of the HUD. If something looks wrong, go back to Original.",
                                                 "Sharp contours too, with a higher Internal Resolution. If it looks wrong, go back to Original."};
    add("video", "hud_quality", "HUD Quality", kQualityHelp[static_cast<usize>(s.hud_quality)],
        {{"original", "Original"}, {"smooth", "Smooth"}, {"enhanced", "Enhanced"}}, kQualities[static_cast<usize>(s.hud_quality)]);
    constexpr std::string_view kIcons[] = {"original", "auto", "keyboard", "playstation", "xbox"};
    constexpr std::string_view kIconsHelp[] = {"The game shows the buttons of the Switch.",
                                               "The game shows the buttons of what you touched last: keyboard and mouse, or controller.",
                                               "The game always shows keys and the mouse.", "The game always shows the buttons of a PlayStation controller.",
                                               "The game always shows the buttons of an Xbox controller."};
    add("video", "button_icons", "Button Icons", kIconsHelp[static_cast<usize>(s.button_icons)],
        {{"original", "Original (Switch)"}, {"auto", "Auto"}, {"keyboard", "Keyboard and Mouse"}, {"playstation", "PlayStation"}, {"xbox", "Xbox"}},
        kIcons[static_cast<usize>(s.button_icons)]);
    add("game", "language", "Language", "Language of the game.",
        {{"en-US", "English (US)"}, {"en-GB", "English (UK)"}, {"ja", "日本語"}, {"fr", "Français"}, {"fr-CA", "Français (Canada)"},
         {"de", "Deutsch"}, {"it", "Italiano"}, {"es", "Español"}, {"es-419", "Español (Latinoamérica)"}, {"ko", "한국어"},
         {"zh-Hans", "简体中文"}, {"zh-Hant", "繁體中文"}},
        s.language);

    category = Category::Sound;
    std::vector<u32> percents = {s.volume};
    for (u32 v = 0; v <= 100; v += 5) {
        if (v != s.volume) percents.push_back(v);
    }
    std::ranges::sort(percents);
    std::vector<Choice> volumes;
    for (const u32 v : percents) volumes.push_back({std::to_string(v), std::to_string(v) + "%"});
    add("audio", "volume", "Volume", "Volume of the whole game, and of the launcher.", std::move(volumes), std::to_string(s.volume));
    add("audio", "mute", "Mute", "No sound at all, in the game and in the launcher.", on_off, as_switch(s.mute));
    std::vector<Choice> outputs;
    for (const SoundOutput& o : kSoundOutputs) outputs.push_back({std::string(o.name), std::string(o.label)});
    add("audio", "output", "Sound Output", "The speakers the game mixes its sound for. If something sounds wrong, go back to Original.",
        std::move(outputs), kSoundOutputs[s.sound_output].name);

    category = Category::Controls;
    std::vector<float> speeds = {s.mouse_speed};
    for (int tenths = 1; tenths <= 100; tenths += tenths < 20 ? 1 : tenths < 50 ? 5 : 10) {
        const float v = static_cast<float>(tenths) / 10.0f;
        if (v != s.mouse_speed) speeds.push_back(v);
    }
    std::ranges::sort(speeds);
    std::vector<Choice> speed_choices;
    for (const float v : speeds) speed_choices.push_back({written(v), written(v)});
    add("mouse", "speed", "Mouse Speed", "How fast the mouse turns the camera.", std::move(speed_choices), written(s.mouse_speed));
    add("mouse", "invert_y", "Invert Mouse", "Swaps up and down in the camera.", on_off, as_switch(s.invert_mouse_y));

    category = Category::Launcher;
    add("launcher", "ambience", "Ambience", "The quiet sound behind the menus of this launcher.", on_off, as_switch(s.launcher_ambience));
    add("launcher", "menu_sounds", "Menu Sounds", "The sounds of moving and choosing in this launcher.", on_off, as_switch(s.launcher_menu_sounds));
    add("launcher", "borders", "Window Borders", "Of this launcher. Without them, drag any free place to move the window.", on_off, as_switch(s.launcher_borders));
    add("log", "file", "Log", "Keeps the errors of the game and more in b2recomp.log. It helps to find out what went wrong.", on_off, as_switch(s.log));
    const auto add_part = [&](std::string_view key, std::string_view label, std::string_view help, bool on) {
        add("log", key, label, help, s.log ? on_off : std::vector<Choice>{{as_switch(on), "Off"}}, as_switch(on));
    };
    add_part("performance", "Log Performance", "The frame rate in the log, every 100 frames.", s.log_performance);
    add_part("game_calls", "Log Game Calls", "What the game asks the system for in the log: files, memory, threads and sound.", s.log_game_calls);
    return out;
}

}  // namespace b2::platform
