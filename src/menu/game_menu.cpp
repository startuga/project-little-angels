#include "menu/game_menu.hpp"

#include "platform/upscaler_files.hpp"

#include <SDL3/SDL_timer.h>

#include <algorithm>
#include <cmath>
#include <numeric>
#include <string>

namespace b2::menu {

namespace {

constexpr Rect kPanel{30, 36, 600, 648};
constexpr float kMargin = 20;  // Inside of it
constexpr float kLeft = kPanel.x + kMargin, kInside = kPanel.w - 2 * kMargin;

struct Switch {
    bool rt::Cheats::*on;
    std::string_view label, help;
};
constexpr Switch kSwitches[] = {
    {&rt::Cheats::invincible, "Invincible", "Attacks go through the character."},
    {&rt::Cheats::infinite_health, "Infinite Health", "Attacks still hit, but take no health away."},
    {&rt::Cheats::infinite_magic, "Infinite Magic", "The magic is always full. Only Umbran Climax uses it up, so that it ends."},
    {&rt::Cheats::infinite_jumps, "Infinite Jumps", "After a jump in the air there can always be another one."},
};
constexpr u32 kMostHalos = 4;

std::vector<platform::Option> options_of(const rt::Cheats& cheats) {
    std::vector<platform::Option> out;
    for (const Switch& s : kSwitches) out.push_back({.section = {}, .key = {}, .label = s.label, .help = s.help, .choices = {{"", "Off"}, {"", "On"}}, .current = cheats.*s.on});
    platform::Option halos{.section = {}, .key = {}, .label = "Halos", .help = "How much the halos that you pick up are worth.", .choices = {{"", "Original"}}, .current = cheats.halos - 1};
    for (u32 i = 2; i <= kMostHalos; ++i) halos.choices.push_back({"", std::to_string(i) + "x"});
    out.push_back(std::move(halos));
    return out;
}

constexpr int kPointsShown = 9;
constexpr std::string_view kPointsHelp = "What was not saved is lost. The game saves by itself when it gets there, so Continue starts there too.";

double seconds() { return static_cast<double>(SDL_GetTicksNS()) / 1e9; }

// The button of the touch pad, or both sticks pressed together. The game does nothing with them.
bool opens(const SDL_GamepadButtonEvent& e) {
    SDL_Gamepad* const pad = SDL_GetGamepadFromID(e.which);
    if (e.button == SDL_GAMEPAD_BUTTON_LEFT_STICK) return SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_RIGHT_STICK);
    if (e.button == SDL_GAMEPAD_BUTTON_RIGHT_STICK) return SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_LEFT_STICK);
    return e.button == SDL_GAMEPAD_BUTTON_TOUCHPAD;
}

// The game only asks for these when it starts
bool only_at_start(std::string_view key) { return key == "language" || key == "output"; }

}  // namespace

void GameMenu::open(bool cheats, const Buttons& buttons) {
    open_ = true;
    buttons_ = buttons;
    mouse_ = not_saved_ = false;
    show(cheats);
}

void GameMenu::show(bool cheats) {
    in_cheats_ = cheats;
    if (cheats) {
        current_ = story_.current ? story_.current() : std::nullopt;
        chapters_ = chapters_of(story_.places ? story_.places() : std::vector<rt::Place>{});
        chapter_ = 0;
        for (usize i = 0; current_ && i < chapters_.size(); ++i) {
            if (std::ranges::any_of(chapters_[i].points, [&](const Point& p) { return p.place.phase == current_->phase; })) chapter_ = i;
        }
    }
    list();
    select_first();
}

void GameMenu::close() {
    if (!save() && !not_saved_) not_saved_ = stale_ = true;  // It says so and closes the next time
    else open_ = false;
}

void GameMenu::list() {
    options_ = in_cheats_ ? options_of(cheats_) : options_of(tab_, file_.values());
    selected_ = std::clamp(selected_, 0, static_cast<int>(options_.size()) - 1);
    stale_ = true;
}

void GameMenu::select(int index) {
    selected_ = index;
    asked_ = -1;
    message_ = {};
    stale_ = true;
}

// Of the points, the one where the player is
void GameMenu::select_first() {
    select(0);
    if (!in_cheats_ || !at_chapters_ || chapters_.empty()) return;
    const std::vector<Point>& points = chapters_[chapter_].points;
    const auto here = std::ranges::find_if(points, [&](const Point& p) { return is_here(p); });
    if (here != points.end()) select(static_cast<int>(here - points.begin()));
}

void GameMenu::go_to(platform::Category tab) {
    if (tab == tab_) return;
    tab_ = tab;
    selected_ = 0;
    list();
}

void GameMenu::change(int direction) {
    const platform::Option& o = options_[static_cast<usize>(selected_)];
    if (o.choices.size() == 1) return;
    file_.set(o.section, o.key, next_choice(o, direction).value);
    changed_at_ = seconds();
    list();
}

void GameMenu::change_cheat(int direction) {
    select(selected_);
    rt::Cheats next = cheats_;
    if (const auto i = static_cast<usize>(selected_); i < std::size(kSwitches)) next.*kSwitches[i].on = !(next.*kSwitches[i].on);
    else next.halos = (next.halos + (direction > 0 ? 0 : kMostHalos - 2)) % kMostHalos + 1;
    if (next != rt::Cheats{} && !copy_save()) return;
    cheats_ = next;
    list();
}

bool GameMenu::is_here(const Point& point) const { return current_ && current_->phase == point.place.phase && current_->text == point.place.text; }

void GameMenu::go_to_point() {
    const bool sure = asked_ == selected_;
    select(selected_);
    if (chapters_.empty() || !current_) {
        message_ = "First start or continue a game.";
        return;
    }
    if (!sure || !copy_save()) {
        asked_ = selected_;
        return;
    }
    go_ = chapters_[chapter_].points[static_cast<usize>(selected_)].place;
    close();
}

// Before the first thing that changes what the game saves. When there is no copy it says so, and goes on without it the next time.
bool GameMenu::copy_save() {
    if (std::exchange(save_copied_, true) || !story_.copy_save) return true;
    const bool copied = story_.copy_save();
    message_ = copied ? "There is now a copy of the save in \"savedata before cheats\"." : "The save could not be copied. Press again to go on without a copy.";
    return copied;
}

void GameMenu::press(Action action) {
    const bool points = in_cheats_ && at_chapters_;
    const int direction = action == Action::Left ? -1 : 1;
    switch (action) {
        case Action::Back: close(); return;
        case Action::OtherMenu: show(!in_cheats_); return;
        case Action::PreviousTab: case Action::NextTab:
            if (!in_cheats_) return go_to(next_tab(tab_, action == Action::NextTab));
            at_chapters_ = !at_chapters_;
            select_first();
            return;
        case Action::Up: case Action::Down: {
            const usize count = !points ? options_.size() : chapters_.empty() ? 1 : chapters_[chapter_].points.size();
            select(static_cast<int>((static_cast<usize>(selected_) + (action == Action::Up ? count - 1 : 1)) % count));
            return;
        }
        case Action::Left: case Action::Right:
            if (!points) break;
            if (!chapters_.empty()) chapter_ = (chapter_ + (direction > 0 ? 1 : chapters_.size() - 1)) % chapters_.size();
            select(0);
            return;
        case Action::Ok:
            if (points) return go_to_point();
            break;
    }
    if (in_cheats_) change_cheat(direction);
    else change(direction);
}

bool GameMenu::take(const SDL_Event& e, SDL_Window* window) {
    const auto place = [&](float x, float y) {  // In the space of the canvas
        const float density = SDL_GetWindowPixelDensity(window);
        return std::pair(x * density / scale_, (y * density - top_) / scale_);
    };
    const bool cheats = e.key.scancode == SDL_SCANCODE_F6;
    if (e.type == SDL_EVENT_KEY_DOWN && (cheats || e.key.scancode == SDL_SCANCODE_F5) && !(e.key.mod & (SDL_KMOD_ALT | SDL_KMOD_CTRL | SDL_KMOD_GUI))) {
        if (e.key.repeat) return true;
        if (open_ && cheats == in_cheats_) close();
        else open(cheats, {});
        return true;
    }
    if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && opens(e.gbutton)) {
        if (open_) close();
        else open(false, buttons_of(SDL_GetGamepadFromID(e.gbutton.which)));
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
            else if (e.gbutton.button == SDL_GAMEPAD_BUTTON_NORTH) press(Action::OtherMenu);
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
                select(s.index);
                break;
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
            if (spot.index >= 0 && spot.index != selected_) select(spot.index);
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
    if (in_cheats_) return asked_ >= 0 && message_.empty() ? "Press again to go there." : message_;
    const std::string_view key = options_[static_cast<usize>(selected_)].key;
    const platform::Settings& s = file_.values();
    bool other_upscaler = false;
    if (const platform::UpscalerFile* const file = platform::file_of(s.upscaler); file && (key.starts_with("upscaler") || key.starts_with("dlss_"))) {
        std::error_code ec;
        if (!std::filesystem::exists(running_.upscaler_folder / file->name, ec)) return "The launcher still has to download it.";
        const UpscalerState state = running_.upscalers[static_cast<usize>(s.upscaler)];
        if (state == UpscalerState::CannotRun) return "It does not work on this PC. The log says why.";
        other_upscaler = state == UpscalerState::NextStart;
    }
    return only_at_start(key) || other_upscaler ? "Changes the next time the game starts." : "";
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

// One after the other, between their two keys
void GameMenu::draw_tabs(const std::vector<std::string_view>& names, usize current) {
    constexpr float kTabTop = kPanel.y + 64, kTabHeight = 32, kKey = 30;
    Canvas& canvas = *canvas_;
    const TextStyle tab_style{.size = 17, .align = Align::Center, .spacing = 0.3f};
    std::vector<float> widths;
    for (const std::string_view name : names) widths.push_back(canvas.text_width(name, tab_style));
    const float total = std::accumulate(widths.begin(), widths.end(), 0.0f);
    const float room = (kInside - 2 * (kKey + 4) - total) / static_cast<float>(names.size());  // Around each name
    float x = kLeft + kKey + 4;
    for (usize i = 0; i < names.size(); ++i) {
        const Rect box{x, kTabTop, widths[i] + room, kTabHeight};
        TextStyle style = tab_style;
        style.color = i == current ? kBright : kDim;
        canvas.text(names[i], box, style);
        if (i == current) canvas.line({box.x, box.y + box.h - 1, box.w, 2}, 1);
        if (!in_cheats_) spots_.push_back({box, -1, std::nullopt, static_cast<platform::Category>(i)});
        else if (i != current) spots_.push_back({box, -1, Action::NextTab});  // There are only two
        x += box.w;
    }
    const Rect previous{kLeft, kTabTop + 5, kKey, 22}, next{kLeft + kInside - kKey, kTabTop + 5, kKey, 22};
    canvas.key(buttons_.previous_tab, previous);
    canvas.key(buttons_.next_tab, next);
    spots_.push_back({previous, -1, Action::PreviousTab});
    spots_.push_back({next, -1, Action::NextTab});
}

// The chapter, and below it its points, or as many as fit
void GameMenu::draw_points(float top, float bottom) {
    constexpr float kHeader = 40, kArrow = 34, kGap = 5;
    Canvas& canvas = *canvas_;
    if (chapters_.empty()) return;
    const Chapter& chapter = chapters_[chapter_];
    const int count = static_cast<int>(chapter.points.size());
    canvas.text(chapter.name, {kLeft, top - 4, kInside, kHeader}, {.size = 22, .color = kBright, .align = Align::Center, .spacing = 0.8f});
    canvas.text(std::to_string(selected_ + 1) + " / " + std::to_string(count), {kLeft, top - 4, kInside - 10, kHeader}, {.size = 16, .color = kDim, .align = Align::Right});
    for (const bool forward : {false, true}) {
        const Rect arrow{kPanel.x + kPanel.w / 2 + (forward ? 110 : -110 - kArrow), top - 4, kArrow, kHeader};
        canvas.arrow(arrow.x + kArrow / 2, arrow.y + kHeader / 2, forward, 1);
        spots_.push_back({arrow, -1, forward ? Action::Right : Action::Left});
    }

    top += kHeader;
    const float step = (bottom - top) / kPointsShown;
    first_ = std::clamp(first_, std::max(selected_ - kPointsShown + 1, 0), selected_);
    first_ = std::clamp(first_, 0, std::max(count - kPointsShown, 0));
    for (int i = first_; i < std::min(first_ + kPointsShown, count); ++i) {
        const Point& point = chapter.points[static_cast<usize>(i)];
        const bool on = i == selected_, here = is_here(point);
        const Rect box{kPanel.x + 6, top + step * static_cast<float>(i - first_), kPanel.w - 12, step - kGap};
        canvas.row(box, on);
        canvas.text(point.name, {box.x + 28, box.y - kGap / 2, 400, step}, {.size = 20, .color = on ? kBright : kDim, .spacing = 0.8f, .shorten = true});
        const std::string side = here ? "You are here" : point.area > 0 ? "Area " + std::to_string(point.area) : "";
        canvas.text(side, {box.x + 430, box.y - kGap / 2, box.w - 430 - 28, step}, {.size = 16, .color = here ? kGold : on ? kBright : kDim, .align = Align::Right});
        spots_.push_back({box, i, Action::Ok});
    }
    if (count > kPointsShown) {
        const float height = bottom - top - kGap, part = height / static_cast<float>(count), x = kPanel.x + kPanel.w - 15;
        canvas.line({x, top, 5, height}, 0.25f);
        canvas.line({x, top + part * static_cast<float>(first_), 5, part * kPointsShown}, 1);
    }
}

void GameMenu::draw() {
    constexpr float kTop = kPanel.y + 110, kBottom = kPanel.y + 494;
    const bool points = in_cheats_ && at_chapters_;
    Canvas& canvas = *canvas_;
    spots_.clear();
    canvas.begin(0, kPanel, scale_);
    canvas.panel(kPanel);
    canvas.text(in_cheats_ ? "CHEATS" : "GAME OPTIONS", {kLeft, kPanel.y + 12, kInside, 44}, {.size = 29, .color = kBright, .align = Align::Center, .spacing = 2.5f});
    if (in_cheats_) draw_tabs({"Cheats", "Chapters"}, at_chapters_);
    else draw_tabs({platform::kCategoryNames, platform::kCategoryNames + kTabs}, static_cast<usize>(tab_));

    const platform::Option& chosen = options_[static_cast<usize>(points ? 0 : selected_)];
    if (points) draw_points(kTop, kBottom);
    else draw_rows(canvas, options_, selected_, kTop, kBottom, {.left = kPanel.x + 6, .width = kPanel.w - 12, .label = 28, .previous = 280, .next = 546, .arrow = 34, .letters = 20}, spots_);
    std::string help(points ? kPointsHelp : chosen.help);
    if (in_cheats_ && !points) help += "\nAll cheats are off again the next time the game starts.";
    canvas.text(help, {kLeft + 10, kPanel.y + 498, kInside - 20, 70}, {.size = 18, .color = kSoft, .align = Align::Center, .spacing = 0.3f, .smallest = 12});
    canvas.text(notice(), {kLeft, kPanel.y + 570, kInside, 30}, {.size = 18, .color = kGold, .align = Align::Center, .spacing = 0.3f, .smallest = 12});
    float right = draw_hint(kPanel.x + kPanel.w - kMargin, "Back to the game", buttons_.back, Action::Back);
    if (points || chosen.choices.size() > 1) right = draw_hint(right, points ? "Go there" : "Change", buttons_.ok, Action::Ok);
    draw_hint(right, in_cheats_ ? "Options" : "Cheats", buttons_.gamepad ? buttons_.other_menu : in_cheats_ ? "F5" : "F6", Action::OtherMenu);

    picture_.size = Canvas::size_of(kPanel, scale_);
    picture_.x = static_cast<u32>(std::lround(kPanel.x * scale_));
    picture_.y = static_cast<u32>(std::lround(kPanel.y * scale_ + top_));
    picture_.pixels.resize(usize{picture_.size.width} * picture_.size.height * 4);
    canvas.end(picture_.pixels.data());
    ++picture_.serial;
    stale_ = false;
}

}  // namespace b2::menu
