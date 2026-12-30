#include "launcher.hpp"

#include "common/product.hpp"

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <windows.h>

#include <algorithm>
#include <exception>
#include <filesystem>
#include <iterator>
#include <stdexcept>

using namespace b2::launcher;
using namespace b2::menu;

namespace {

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

struct Screen {
    SDL_Window* window;
    const Canvas& canvas;
    const Launcher& launcher;
    ~Screen() { SDL_SetWindowHitTest(window, nullptr, nullptr); }  // The window lives longer than the other two
};

// Without borders the window has nothing to hold it by: its edges resize it, and what is free inside moves it
SDL_HitTestResult part_of_window(SDL_Window* window, const SDL_Point* at, void* data) {
    const auto& [_, canvas, launcher] = *static_cast<const Screen*>(data);
    int width = 0, height = 0;
    SDL_GetWindowSize(window, &width, &height);
    const int edge = static_cast<int>(6 * SDL_GetWindowDisplayScale(window));
    const bool left = at->x < edge, right = at->x >= width - edge, top = at->y < edge, bottom = at->y >= height - edge;
    if (!(SDL_GetWindowFlags(window) & SDL_WINDOW_MAXIMIZED)) {
        if (top) return left ? SDL_HITTEST_RESIZE_TOPLEFT : right ? SDL_HITTEST_RESIZE_TOPRIGHT : SDL_HITTEST_RESIZE_TOP;
        if (bottom) return left ? SDL_HITTEST_RESIZE_BOTTOMLEFT : right ? SDL_HITTEST_RESIZE_BOTTOMRIGHT : SDL_HITTEST_RESIZE_BOTTOM;
        if (left) return SDL_HITTEST_RESIZE_LEFT;
        if (right) return SDL_HITTEST_RESIZE_RIGHT;
    }
    const float density = SDL_GetWindowPixelDensity(window);
    const float x = canvas.x_of(static_cast<float>(at->x) * density), y = canvas.y_of(static_cast<float>(at->y) * density);
    return launcher.uses(x, y) ? SDL_HITTEST_NORMAL : SDL_HITTEST_DRAGGABLE;
}

void run(int argc, char** argv) {
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) throw std::runtime_error(SDL_GetError());
    SDL_Window* window = create_window();
    Canvas canvas(static_cast<HWND__*>(SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr)));
    wchar_t program[32768];
    GetModuleFileNameW(nullptr, program, static_cast<DWORD>(std::size(program)));
    Launcher launcher(window, program);
    for (int i = 1; i < argc; ++i) launcher.add_file(argv[i]);  // Files dropped on the icon of the program

    Buttons buttons;
    Repeater repeater;
    const float density = SDL_GetWindowPixelDensity(window);
    Screen screen{window, canvas, launcher};
    bool shown = false, borders = true;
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
                case SDL_EVENT_GAMEPAD_ADDED: SDL_OpenGamepad(ev.gdevice.which); break;
                case SDL_EVENT_GAMEPAD_REMOVED:
                    if (SDL_Gamepad* g = SDL_GetGamepadFromID(ev.gdevice.which)) SDL_CloseGamepad(g);
                    buttons = {};
                    break;
                case SDL_EVENT_GAMEPAD_BUTTON_DOWN: {
                    buttons = buttons_of(SDL_GetGamepadFromID(ev.gbutton.which));
                    if (const auto action = action_of(static_cast<SDL_GamepadButton>(ev.gbutton.button))) launcher.press(*action);
                    break;
                }
                default: break;
            }
        }
        const double now = static_cast<double>(SDL_GetTicksNS()) / 1e9;
        if (const auto action = repeater.step(held_direction(), now)) launcher.press(*action);
        launcher.update(now);
        if (borders != launcher.borders()) {
            borders = !borders;
            SDL_SetWindowBordered(window, borders);
            SDL_SetWindowHitTest(window, borders ? nullptr : part_of_window, &screen);  // With borders Windows does it
        }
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
