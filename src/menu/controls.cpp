#include "menu/controls.hpp"

#include "common/types.hpp"

#include <memory>

namespace b2::menu {

namespace {

std::string button_name(SDL_Gamepad* gamepad, SDL_GamepadButton button) {
    switch (SDL_GetGamepadButtonLabel(gamepad, button)) {
        case SDL_GAMEPAD_BUTTON_LABEL_A: return "A";
        case SDL_GAMEPAD_BUTTON_LABEL_B: return "B";
        case SDL_GAMEPAD_BUTTON_LABEL_X: return "X";
        case SDL_GAMEPAD_BUTTON_LABEL_Y: return "Y";
        case SDL_GAMEPAD_BUTTON_LABEL_TRIANGLE: return "△";
        case SDL_GAMEPAD_BUTTON_LABEL_CROSS: return "✕";
        case SDL_GAMEPAD_BUTTON_LABEL_CIRCLE: return "○";
        default: return button == SDL_GAMEPAD_BUTTON_EAST ? "A" : button == SDL_GAMEPAD_BUTTON_NORTH ? "X" : "B";  // As on the console
    }
}

}  // namespace

Buttons buttons_of(SDL_Gamepad* gamepad) {
    Buttons out{.ok = button_name(gamepad, SDL_GAMEPAD_BUTTON_EAST), .back = button_name(gamepad, SDL_GAMEPAD_BUTTON_SOUTH),
                .previous_tab = "LB", .next_tab = "RB", .other_menu = button_name(gamepad, SDL_GAMEPAD_BUTTON_NORTH), .gamepad = true};
    switch (SDL_GetGamepadType(gamepad)) {
        case SDL_GAMEPAD_TYPE_PS3: case SDL_GAMEPAD_TYPE_PS4: case SDL_GAMEPAD_TYPE_PS5:
            out.previous_tab = "L1";
            out.next_tab = "R1";
            break;
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO: case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT: case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR:
        case SDL_GAMEPAD_TYPE_GAMECUBE:
            out.previous_tab = "L";
            out.next_tab = "R";
            break;
        default: break;
    }
    return out;
}

std::optional<Action> action_of(SDL_GamepadButton button) {
    switch (button) {
        case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return Action::PreviousTab;
        case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return Action::NextTab;
        case SDL_GAMEPAD_BUTTON_EAST:
        case SDL_GAMEPAD_BUTTON_START: return Action::Ok;
        case SDL_GAMEPAD_BUTTON_SOUTH: return Action::Back;
        default: return std::nullopt;
    }
}

std::optional<Action> action_of(const SDL_KeyboardEvent& key) {
    switch (key.scancode) {
        case SDL_SCANCODE_UP:
        case SDL_SCANCODE_W: return Action::Up;
        case SDL_SCANCODE_DOWN:
        case SDL_SCANCODE_S: return Action::Down;
        case SDL_SCANCODE_LEFT:
        case SDL_SCANCODE_A: return Action::Left;
        case SDL_SCANCODE_RIGHT:
        case SDL_SCANCODE_D: return Action::Right;
        case SDL_SCANCODE_Q:
        case SDL_SCANCODE_PAGEUP: return Action::PreviousTab;
        case SDL_SCANCODE_E:
        case SDL_SCANCODE_PAGEDOWN: return Action::NextTab;
        case SDL_SCANCODE_TAB: return key.mod & SDL_KMOD_SHIFT ? Action::PreviousTab : Action::NextTab;
        case SDL_SCANCODE_RETURN:
        case SDL_SCANCODE_KP_ENTER: return key.repeat ? std::nullopt : std::optional(Action::Ok);
        case SDL_SCANCODE_ESCAPE:
        case SDL_SCANCODE_BACKSPACE: return key.repeat ? std::nullopt : std::optional(Action::Back);
        default: return std::nullopt;
    }
}

std::optional<Action> held_direction() {
    int count = 0;
    const std::unique_ptr<SDL_JoystickID[], decltype(&SDL_free)> ids(SDL_GetGamepads(&count), SDL_free);
    for (int i = 0; ids && i < count; ++i) {
        SDL_Gamepad* const g = SDL_GetGamepadFromID(ids[static_cast<usize>(i)]);
        if (!g) continue;
        const int x = SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFTX), y = SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFTY);
        constexpr int kHeld = 18000;
        if (SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_DPAD_UP) || y < -kHeld) return Action::Up;
        if (SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_DPAD_DOWN) || y > kHeld) return Action::Down;
        if (SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_DPAD_LEFT) || x < -kHeld) return Action::Left;
        if (SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_DPAD_RIGHT) || x > kHeld) return Action::Right;
    }
    return std::nullopt;
}

std::optional<Action> Repeater::step(std::optional<Action> held, double now) {
    if (held != held_) next_ = now;
    const bool first = held != held_;
    held_ = held;
    if (!held || now < next_) return std::nullopt;
    next_ = now + (first ? 0.45 : 0.11);
    return held;
}

}  // namespace b2::menu
