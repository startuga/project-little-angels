#include "launcher.hpp"

#include "common/product.hpp"

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <windows.h>

#include <algorithm>
#include <exception>
#include <filesystem>
#include <iterator>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

using namespace b2::launcher;

namespace {

std::string button_name(SDL_Gamepad* gamepad, SDL_GamepadButton button) {
    switch (SDL_GetGamepadButtonLabel(gamepad, button)) {
        case SDL_GAMEPAD_BUTTON_LABEL_A: return "A";
        case SDL_GAMEPAD_BUTTON_LABEL_B: return "B";
        case SDL_GAMEPAD_BUTTON_LABEL_X: return "X";
        case SDL_GAMEPAD_BUTTON_LABEL_Y: return "Y";
        case SDL_GAMEPAD_BUTTON_LABEL_CROSS: return "✕";
        case SDL_GAMEPAD_BUTTON_LABEL_CIRCLE: return "○";
        default: return button == SDL_GAMEPAD_BUTTON_EAST ? "A" : "B";  // As on the console
    }
}

// The same buttons as in the menus of the game
std::optional<Action> action_of(SDL_GamepadButton button) {
    switch (button) {
        case SDL_GAMEPAD_BUTTON_EAST:
        case SDL_GAMEPAD_BUTTON_START: return Action::Ok;
        case SDL_GAMEPAD_BUTTON_SOUTH: return Action::Back;
        case SDL_GAMEPAD_BUTTON_DPAD_UP: return Action::Up;
        case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return Action::Down;
        case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return Action::Left;
        case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return Action::Right;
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
        case SDL_SCANCODE_RETURN:
        case SDL_SCANCODE_KP_ENTER: return key.repeat ? std::nullopt : std::optional(Action::Ok);
        case SDL_SCANCODE_ESCAPE:
        case SDL_SCANCODE_BACKSPACE: return key.repeat ? std::nullopt : std::optional(Action::Back);
        default: return std::nullopt;
    }
}

// Turns a direction that is held, on the stick or the pad, into repeated steps
class Repeater {
public:
    std::optional<Action> step(std::optional<Action> held, double now) {
        if (held != held_) next_ = now;
        const bool first = held != held_;
        held_ = held;
        if (!held || now < next_) return std::nullopt;
        next_ = now + (first ? 0.45 : 0.11);
        return held;
    }

private:
    std::optional<Action> held_;
    double next_ = 0;
};

std::optional<Action> held_direction(const std::vector<SDL_Gamepad*>& gamepads) {
    for (SDL_Gamepad* g : gamepads) {
        const int x = SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFTX), y = SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFTY);
        constexpr int kHeld = 18000;
        if (SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_DPAD_UP) || y < -kHeld) return Action::Up;
        if (SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_DPAD_DOWN) || y > kHeld) return Action::Down;
        if (SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_DPAD_LEFT) || x < -kHeld) return Action::Left;
        if (SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_DPAD_RIGHT) || x > kHeld) return Action::Right;
    }
    return std::nullopt;
}

SDL_Window* create_window() {
    const SDL_DisplayID display = SDL_GetPrimaryDisplay();
    SDL_Rect area{0, 0, 1280, 720};
    SDL_GetDisplayUsableBounds(display, &area);
    const float wanted = std::max(SDL_GetDisplayContentScale(display), 1.0f);
    const float most = 0.8f * std::min(static_cast<float>(area.w) / kWidth, static_cast<float>(area.h) / kHeight);
    const float scale = std::min(wanted, most);
    SDL_Window* window = SDL_CreateWindow(b2::kProductName, static_cast<int>(kWidth * scale), static_cast<int>(kHeight * scale),
                                          SDL_WINDOW_HIDDEN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!window) throw std::runtime_error(SDL_GetError());
    SDL_SetWindowAspectRatio(window, kWidth / kHeight, kWidth / kHeight);
    SDL_SetWindowMinimumSize(window, 640, 360);
    return window;
}

void run(int argc, char** argv) {
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) throw std::runtime_error(SDL_GetError());
    SDL_Window* window = create_window();
    Canvas canvas(static_cast<HWND__*>(SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr)));
    wchar_t program[32768];
    GetModuleFileNameW(nullptr, program, static_cast<DWORD>(std::size(program)));
    Launcher launcher(window, program);
    for (int i = 1; i < argc; ++i) launcher.add_file(argv[i]);  // Files dropped on the icon of the program

    std::vector<SDL_Gamepad*> gamepads;
    Buttons buttons;
    Repeater repeater;
    const float density = SDL_GetWindowPixelDensity(window);
    bool shown = false;
    while (!launcher.finished()) {
        SDL_Event ev;
        if (SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED) SDL_WaitEventTimeout(nullptr, 100);
        while (SDL_PollEvent(&ev)) {
            switch (ev.type) {
                case SDL_EVENT_QUIT: launcher.close(); break;
                case SDL_EVENT_KEY_DOWN:
                    if (const auto action = action_of(ev.key)) {
                        buttons = {};
                        launcher.press(*action);
                    }
                    break;
                case SDL_EVENT_MOUSE_MOTION: launcher.point(canvas.x_of(ev.motion.x * density), canvas.y_of(ev.motion.y * density)); break;
                case SDL_EVENT_MOUSE_BUTTON_DOWN:
                    if (ev.button.button == SDL_BUTTON_LEFT) launcher.click(canvas.x_of(ev.button.x * density), canvas.y_of(ev.button.y * density));
                    if (ev.button.button == SDL_BUTTON_RIGHT) launcher.press(Action::Back);
                    break;
                case SDL_EVENT_MOUSE_WHEEL:
                    if (ev.wheel.y != 0) launcher.press(ev.wheel.y > 0 ? Action::Up : Action::Down);
                    break;
                case SDL_EVENT_DROP_FILE: launcher.add_file(ev.drop.data); break;
                case SDL_EVENT_GAMEPAD_ADDED:
                    if (SDL_Gamepad* g = SDL_OpenGamepad(ev.gdevice.which)) gamepads.push_back(g);
                    break;
                case SDL_EVENT_GAMEPAD_REMOVED:
                    if (SDL_Gamepad* g = SDL_GetGamepadFromID(ev.gdevice.which)) {
                        std::erase(gamepads, g);
                        SDL_CloseGamepad(g);
                    }
                    buttons = {};
                    break;
                case SDL_EVENT_GAMEPAD_BUTTON_DOWN: {
                    SDL_Gamepad* g = SDL_GetGamepadFromID(ev.gbutton.which);
                    buttons = {button_name(g, SDL_GAMEPAD_BUTTON_EAST), button_name(g, SDL_GAMEPAD_BUTTON_SOUTH), true};
                    const auto action = action_of(static_cast<SDL_GamepadButton>(ev.gbutton.button));
                    if (action == Action::Ok || action == Action::Back) launcher.press(*action);  // Directions repeat, below
                    break;
                }
                default: break;
            }
        }
        const double now = static_cast<double>(SDL_GetTicksNS()) / 1e9;
        if (const auto action = repeater.step(held_direction(gamepads), now)) launcher.press(*action);
        launcher.update(now);
        if (SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED) continue;
        canvas.begin(now);
        launcher.draw(canvas, buttons);
        canvas.end();
        if (!shown) SDL_ShowWindow(window);  // With the first picture already in it
        shown = true;
    }
    SDL_HideWindow(window);
}

}  // namespace

int main(int argc, char** argv) {
    int code = 0;
    try {
        run(argc, argv);
    } catch (const std::exception& e) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, b2::kProductName, e.what(), nullptr);
        code = 1;
    }
    SDL_Quit();
    return code;
}
