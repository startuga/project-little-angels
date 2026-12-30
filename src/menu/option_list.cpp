#include "menu/option_list.hpp"

#include <SDL3/SDL_stdinc.h>
#include <SDL3/SDL_video.h>
#include <windows.h>

#include <algorithm>

namespace b2::menu {

namespace {

// The resolutions of the monitor that shows `area`. SDL can list them too, but it takes over a second.
std::vector<platform::ScreenSize> monitor_modes(const SDL_Rect& area) {
    std::vector<platform::ScreenSize> out;
    const HMONITOR monitor = MonitorFromPoint({area.x + area.w / 2, area.y + area.h / 2}, MONITOR_DEFAULTTONEAREST);
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(monitor, reinterpret_cast<MONITORINFO*>(&info))) return out;
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    for (DWORD i = 0; EnumDisplaySettingsW(info.szDevice, i, &mode); ++i) out.push_back({mode.dmPelsWidth, mode.dmPelsHeight});
    return out;
}

}  // namespace

platform::Category next_tab(platform::Category tab, bool forward) {
    return static_cast<platform::Category>((static_cast<int>(tab) + (forward ? 1 : kTabs - 1)) % kTabs);
}

std::vector<platform::Option> options_of(platform::Category page, const platform::Settings& s) {
    SDL_Rect area{0, 0, 1280, 720};
    int count = 0;
    if (SDL_DisplayID* displays = SDL_GetDisplays(&count)) {
        if (count > 0) SDL_GetDisplayBounds(displays[s.monitor <= static_cast<u32>(count) ? s.monitor - 1 : 0], &area);
        SDL_free(displays);
    }
    const auto monitors = static_cast<u32>(std::max(count, 1));
    auto options = platform::list_options(s, monitors, {static_cast<u32>(area.w), static_cast<u32>(area.h)}, monitor_modes(area));
    std::erase_if(options, [&](const platform::Option& o) {
        // They come after the option they depend on, so the chosen row stays
        if (o.key.starts_with("hdr_") && s.hdr == platform::Hdr::Off) return true;
        if (o.key.starts_with("upscaler_") && s.upscaler == platform::Upscaler::Off) return true;
        if (o.key.starts_with("dlss_") && s.upscaler != platform::Upscaler::Dlss) return true;
        return o.category != page;
    });
    return options;
}

const platform::Choice& next_choice(const platform::Option& o, int direction) {
    const usize count = o.choices.size();
    return o.choices[(o.current + (direction > 0 ? 1 : count - 1)) % count];
}

void draw_rows(Canvas& canvas, const std::vector<platform::Option>& options, int selected, float top, float bottom, const RowPlaces& at, std::vector<Spot>& spots) {
    constexpr float kGap = 6;  // Between the rows. The tails of the letters may use it.
    const float step = std::min(48.0f, (bottom - top) / static_cast<float>(options.size())), row_height = step - kGap;
    for (usize i = 0; i < options.size(); ++i) {
        const platform::Option& o = options[i];
        const int index = static_cast<int>(i);
        const bool on = selected == index;
        const Rect box{at.left, top + step * static_cast<float>(i), at.width, row_height};
        const float middle = box.y + row_height / 2;
        const Rect left{box.x + at.previous, box.y, at.arrow, row_height}, right{box.x + at.next, box.y, at.arrow, row_height};
        const bool fixed = o.choices.size() == 1;
        const float letters = std::min({at.letters, 0.75f * step, (at.next - at.previous) / 11});
        canvas.row(box, on);
        canvas.text(o.label, {box.x + at.label, box.y - kGap / 2, at.previous - at.label - 20, step}, {.size = letters, .color = on ? kBright : kDim, .spacing = 0.8f, .shorten = true});
        canvas.text(o.choices[o.current].label, {left.x + at.arrow, box.y - kGap / 2, right.x - left.x - at.arrow, step},
                    {.size = letters, .color = on == fixed ? Color{0.58f, 0.80f, 0.92f, 1} : on ? kBright : kDim, .align = Align::Center, .shorten = true});
        spots.push_back({box, index, std::nullopt});
        if (!on || fixed) continue;
        canvas.arrow(left.x + at.arrow / 2, middle, false, 1);
        canvas.arrow(right.x + at.arrow / 2, middle, true, 1);
        spots.push_back({left, index, Action::Left});
        spots.push_back({right, index, Action::Right});
    }
}

}  // namespace b2::menu
