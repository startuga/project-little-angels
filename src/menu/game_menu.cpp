#include "menu/game_menu.hpp"

#include "platform/upscaler_files.hpp"

#include <SDL3/SDL_timer.h>

#include <algorithm>
#include <cmath>

namespace b2::menu {

namespace {

constexpr Rect kPanel{30, 36, 600, 648};
constexpr float kMargin = 20;  // Inside of it

double seconds() { return static_cast<double>(SDL_GetTicksNS()) / 1e9; }

// The button of the touch pad, or both sticks pressed together. The game does nothing with them.
bool opens(const SDL_GamepadButtonEvent& e) {
    SDL_Gamepad* const pad = SDL_GetGamepadFromID(e.which);
    if (e.button == SDL_GAMEPAD_BUTTON_LEFT_STICK) return SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_RIGHT_STICK);
    if (e.button == SDL_GAMEPAD_BUTTON_RIGHT_STICK) return SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_LEFT_STICK);
    return e.button == SDL_GAMEPAD_BUTTON_TOUCHPAD;
}

bool only_at_start(std::string_view key) {
    static constexpr std::string_view kKeys[] = {"frame_rate", "hdr", "hdr_highlights", "aspect_ratio", "monitor",
                                                 "button_icons", "texture_decoding", "language", "output"};
    return std::ranges::find(kKeys, key) != std::end(kKeys);
}

}  // namespace

void GameMenu::open(const Buttons& buttons) {
    open_ = true;
    buttons_ = buttons;
    mouse_ = not_saved_ = false;
    selected_ = 0;
    list();
}

void GameMenu::close() {
    if (!save() && !not_saved_) not_saved_ = stale_ = true;  // It says so and closes the next time
    else open_ = false;
}

void GameMenu::list() {
    options_ = options_of(tab_, file_.values());
    selected_ = std::clamp(selected_, 0, static_cast<int>(options_.size()) - 1);
    stale_ = true;
}

void GameMenu::go_to(platform::Category tab) {
    if (tab == tab_) return;
    tab_ = tab;
    selected_ = 0;
    list();
}

void GameMenu::press(Action action) {
    const int count = static_cast<int>(options_.size());
    int direction = 1;
    switch (action) {
        case Action::Back: close(); return;
        case Action::PreviousTab: case Action::NextTab: go_to(next_tab(tab_, action == Action::NextTab)); return;
        case Action::Up: case Action::Down:
            selected_ = (selected_ + (action == Action::Up ? count - 1 : 1)) % count;
            stale_ = true;
            return;
        case Action::Left: direction = -1; break;
        case Action::Right: case Action::Ok: break;
    }
    const platform::Option& o = options_[static_cast<usize>(selected_)];
    if (o.choices.size() == 1) return;
    file_.set(o.section, o.key, next_choice(o, direction).value);
    changed_at_ = seconds();
    list();
}

bool GameMenu::take(const SDL_Event& e, SDL_Window* window) {
    const auto place = [&](float x, float y) {  // In the space of the canvas
        const float density = SDL_GetWindowPixelDensity(window);
        return std::pair(x * density / scale_, (y * density - top_) / scale_);
    };
    if (e.type == SDL_EVENT_KEY_DOWN && e.key.scancode == SDL_SCANCODE_F5 && !(e.key.mod & (SDL_KMOD_ALT | SDL_KMOD_CTRL | SDL_KMOD_GUI))) {
        if (e.key.repeat) return true;
        if (open_) close();
        else open({});
        return true;
    }
    if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && opens(e.gbutton)) {
        if (open_) close();
        else open(buttons_of(SDL_GetGamepadFromID(e.gbutton.which)));
        return true;
    }
    if (!open_) return false;
    switch (e.type) {
        case SDL_EVENT_KEY_DOWN:
            if (const auto action = action_of(e.key)) {
                stale_ |= buttons_ != Buttons{};
                buttons_ = {};
                mouse_ = false;
                press(*action);
            }
            return true;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN: {
            const Buttons now = buttons_of(SDL_GetGamepadFromID(e.gbutton.which));
            stale_ |= buttons_ != now;
            buttons_ = now;
            mouse_ = false;
            if (const auto action = action_of(static_cast<SDL_GamepadButton>(e.gbutton.button))) press(*action);
            return false;  // The game keeps which controller it was
        }
        case SDL_EVENT_GAMEPAD_REMOVED:
            stale_ = true;
            buttons_ = {};
            return false;
        case SDL_EVENT_MOUSE_MOTION: {
            mouse_ = true;
            const auto [x, y] = place(e.motion.x, e.motion.y);
            for (const Spot& s : spots_) {
                if (s.index < 0 || s.index == selected_ || !s.box.contains(x, y)) continue;
                selected_ = s.index;
                stale_ = true;
            }
            return true;
        }
        case SDL_EVENT_MOUSE_BUTTON_DOWN: {
            mouse_ = true;
            if (e.button.button == SDL_BUTTON_RIGHT) press(Action::Back);
            if (e.button.button != SDL_BUTTON_LEFT) return true;
            const auto [x, y] = place(e.button.x, e.button.y);
            const auto s = std::find_if(spots_.rbegin(), spots_.rend(), [&](const Spot& spot) { return spot.box.contains(x, y); });
            if (s == spots_.rend()) return true;
            const Spot spot = *s;  // The action changes the list
            if (spot.index >= 0) selected_ = spot.index;
            stale_ = true;
            if (spot.action) press(*spot.action);
            if (spot.tab) go_to(*spot.tab);
            return true;
        }
        case SDL_EVENT_MOUSE_WHEEL:
            if (e.wheel.y != 0) press(e.wheel.y > 0 ? Action::Up : Action::Down);
            return true;
        default: return false;
    }
}

void GameMenu::update(double now) {
    const auto held = held_direction();
    if (held) mouse_ = false;
    if (const auto action = repeater_.step(held, now); action && open_) press(*action);
}

std::string_view GameMenu::notice() const {
    if (waits_) return "Starting it. The first time takes a few seconds.";
    if (not_saved_) return "The options could not be written. They last until the game closes.";
    const std::string_view key = options_[static_cast<usize>(selected_)].key;
    const platform::Settings& s = file_.values();
    bool other_upscaler = false;
    if (const platform::UpscalerFile* const file = platform::file_of(s.upscaler); file && key.starts_with("upscaler")) {
        std::error_code ec;
        if (!std::filesystem::exists(running_.upscaler_folder / file->name, ec)) return "The launcher still has to download it.";
        const UpscalerState state = running_.upscalers[static_cast<usize>(s.upscaler)];
        if (state == UpscalerState::CannotRun) return "It does not work on this PC. The log says why.";
        other_upscaler = state == UpscalerState::NextStart;
    }
    const bool other_hdr = key.starts_with("hdr_") && !running_.hdr;
    return only_at_start(key) || other_upscaler || other_hdr ? "Changes the next time the game starts." : "";
}

const GameMenu::Picture& GameMenu::picture(u32 window_width, u32 window_height) {
    const float scale = std::min(static_cast<float>(window_width) / kWidth, static_cast<float>(window_height) / kHeight);
    const float top = (static_cast<float>(window_height) - kHeight * scale) / 2;
    if (!canvas_) canvas_ = std::make_unique<Canvas>();
    if (!stale_ && scale == scale_ && top == top_) return picture_;
    scale_ = scale;
    top_ = top;
    draw();
    return picture_;
}

float GameMenu::draw_hint(float right, std::string_view text, std::string_view button, std::optional<Action> action) {
    const TextStyle style{.size = 19, .color = {0.62f, 0.76f, 0.98f, 1}, .spacing = 0.5f};
    constexpr float kTop = 646;
    const float width = canvas_->text_width(text, style), key = buttons_.gamepad ? 25 : canvas_->text_width(button, {.size = 14}) + 18;
    const float left = right - width - 8 - key;
    canvas_->text(text, {left + key + 8, kTop, width + 10, 30}, style);
    if (buttons_.gamepad) canvas_->round_button(button, left + key / 2, kTop + 15);
    else canvas_->key(button, {left, kTop + 4, key, 22});
    if (action) spots_.push_back({{left - 4, kTop, right - left + 8, 30}, -1, action});
    return left - 26;
}

void GameMenu::draw() {
    constexpr float kLeft = kPanel.x + kMargin, kInside = kPanel.w - 2 * kMargin;
    Canvas& canvas = *canvas_;
    spots_.clear();
    canvas.begin(0, kPanel, scale_);
    canvas.panel(kPanel);
    canvas.text("GAME OPTIONS", {kLeft, kPanel.y + 12, kInside, 44}, {.size = 29, .color = kBright, .align = Align::Center, .spacing = 2.5f});

    // The tabs, one after the other between their two keys
    constexpr float kTabTop = kPanel.y + 64, kTabHeight = 32, kKey = 30;
    const TextStyle tab_style{.size = 17, .align = Align::Center, .spacing = 0.3f};
    float widths[kTabs], total = 0;
    for (int i = 0; i < kTabs; ++i) total += widths[i] = canvas.text_width(platform::kCategoryNames[i], tab_style);
    const float room = (kInside - 2 * (kKey + 4) - total) / kTabs;  // Around each name
    float x = kLeft + kKey + 4;
    for (int i = 0; i < kTabs; ++i) {
        const auto tab = static_cast<platform::Category>(i);
        const Rect box{x, kTabTop, widths[i] + room, kTabHeight};
        TextStyle style = tab_style;
        style.color = tab == tab_ ? kBright : kDim;
        canvas.text(platform::kCategoryNames[i], box, style);
        if (tab == tab_) canvas.line({box.x, box.y + box.h - 1, box.w, 2}, 1);
        spots_.push_back({box, -1, std::nullopt, tab});
        x += box.w;
    }
    const Rect previous{kLeft, kTabTop + 5, kKey, 22}, next{kLeft + kInside - kKey, kTabTop + 5, kKey, 22};
    canvas.key(buttons_.previous_tab, previous);
    canvas.key(buttons_.next_tab, next);
    spots_.push_back({previous, -1, Action::PreviousTab});
    spots_.push_back({next, -1, Action::NextTab});

    draw_rows(canvas, options_, selected_, kPanel.y + 110, kPanel.y + 494, {.left = kPanel.x + 6, .width = kPanel.w - 12, .label = 28, .previous = 280, .next = 546, .arrow = 34, .letters = 20}, spots_);
    const platform::Option& chosen = options_[static_cast<usize>(selected_)];
    canvas.text(chosen.help, {kLeft + 10, kPanel.y + 498, kInside - 20, 70}, {.size = 18, .color = kSoft, .align = Align::Center, .spacing = 0.3f, .smallest = 12});
    canvas.text(notice(), {kLeft, kPanel.y + 570, kInside, 30}, {.size = 18, .color = kGold, .align = Align::Center, .spacing = 0.3f, .smallest = 12});
    const float right = draw_hint(kPanel.x + kPanel.w - kMargin, "Back to the game", buttons_.back, Action::Back);
    if (chosen.choices.size() > 1) draw_hint(right, "Change", buttons_.ok, Action::Ok);

    picture_.size = Canvas::size_of(kPanel, scale_);
    picture_.x = static_cast<u32>(std::lround(kPanel.x * scale_));
    picture_.y = static_cast<u32>(std::lround(kPanel.y * scale_ + top_));
    picture_.pixels.resize(usize{picture_.size.width} * picture_.size.height * 4);
    canvas.end(picture_.pixels.data());
    ++picture_.serial;
    stale_ = false;
}

}  // namespace b2::menu
