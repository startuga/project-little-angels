#include "platform/host_input.hpp"

#include "common/product.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace b2::platform {

namespace {

constexpr i32 kAxisMax = 32767;
constexpr i32 kWalkAxis = 14745;      // ~45% stick when holding Walk (Ctrl)
constexpr i32 kDigitalThresh = 16384; // Threshold for StickL/StickR digital flags
constexpr float kDegreesPerStep = 0.1f;  // Of the mouse, with a speed of 1
// What the game does with its right stick: it ignores the first fifth, and the rest turns the camera up to this many degrees
// in each step of the game, with its own option for the speed in the middle
constexpr float kGameDeadzone = 0.2f, kFullStickDegrees = 2.5f;

struct AutoInputEntry {
    u64 start_frame = 0;
    u64 end_frame = 0;
    u64 btn_mask = 0;
    i32 lx = 0, ly = 0, rx = 0, ry = 0;
};

// What happened since some moment, even if it is over: a quick press can start and end between two pictures
struct Actions {
    bool keys[512]{};
    u32 mouse_buttons = 0;
    u64 pad_buttons = 0;
    float mouse_x = 0, mouse_y = 0;
};

struct HostInputState {
    std::mutex mtx;
    bool keys[512]{};       // Held now
    u32 mouse_buttons = 0;  // The same: kMouseLeft and the others
    Actions recent;  // Since the last picture
    Actions unread;  // In the last pictures, while the game does not read them
    bool taken = true;
    int waiting = 0;  // Pictures the game has not read
    bool mouse_captured = false;
    bool menu = false;
    int since_menu = 1000;  // Pictures since the last one with a menu
    bool held = false;           // See input_hold
    bool capture_later = false;  // The mouse, once it is over
    bool ignored_keys[512]{};    // Down since then
    u64 ignored_pad = 0;

    std::vector<SDL_Gamepad*> gamepads;  // All that are connected
    SDL_Gamepad* gamepad = nullptr;      // The one in use, which is the last one touched
    bool gamepad_last = false;           // It was touched after the keyboard and the mouse

    std::vector<AutoInputEntry> script_entries;
    std::string parsed_script;

    NpadSnapshot latest{};
    u64 kbd_bitmap[4]{};
    std::atomic<i64> sample_counter{1};
};

HostInputState g_in;

u64 parse_button_token(const std::string& raw, i32& lx, i32& ly, i32& rx, i32& ry) {
    std::string tok;
    tok.reserve(raw.size());
    for (char c : raw) tok.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
    if (tok == "A" || tok == "KICK" || tok == "OK" || tok == "ENTER") return npad_btn::A;
    if (tok == "B" || tok == "JUMP" || tok == "BACK") return npad_btn::B;
    if (tok == "X" || tok == "PUNCH") return npad_btn::X;
    if (tok == "Y" || tok == "SHOOT" || tok == "ACTION") return npad_btn::Y;
    if (tok == "L" || tok == "TAUNT") return npad_btn::L;
    if (tok == "R" || tok == "WEAPON") return npad_btn::R;
    if (tok == "ZL" || tok == "LOCKON") return npad_btn::ZL;
    if (tok == "ZR" || tok == "EVADE") return npad_btn::ZR;
    if (tok == "PLUS" || tok == "START" || tok == "PAUSE") return npad_btn::Plus;
    if (tok == "MINUS" || tok == "SELECT" || tok == "MENU") return npad_btn::Minus;
    if (tok == "L3" || tok == "STICKL") return npad_btn::StickL;
    if (tok == "R3" || tok == "STICKR") return npad_btn::StickR;
    if (tok == "LEFT" || tok == "DLEFT") return npad_btn::Left;
    if (tok == "UP" || tok == "DUP") return npad_btn::Up;
    if (tok == "RIGHT" || tok == "DRIGHT") return npad_btn::Right;
    if (tok == "DOWN" || tok == "DDOWN") return npad_btn::Down;
    if (tok == "CHANCE") return npad_btn::X | npad_btn::A;
    if (tok == "CLIMAX") return npad_btn::L;
    if (tok == "LS_UP" || tok == "W") { ly = kAxisMax; return npad_btn::StickLUp; }
    if (tok == "LS_DOWN" || tok == "S") { ly = -kAxisMax; return npad_btn::StickLDown; }
    if (tok == "LS_LEFT" || tok == "A_DIR") { lx = -kAxisMax; return npad_btn::StickLLeft; }
    if (tok == "LS_RIGHT" || tok == "D") { lx = kAxisMax; return npad_btn::StickLRight; }
    if (tok == "RS_LEFT") { rx = -kAxisMax; return npad_btn::StickRLeft; }
    if (tok == "RS_RIGHT") { rx = kAxisMax; return npad_btn::StickRRight; }
    if (tok == "RS_UP") { ry = kAxisMax; return npad_btn::StickRUp; }
    if (tok == "RS_DOWN") { ry = -kAxisMax; return npad_btn::StickRDown; }
    return 0;
}

std::vector<AutoInputEntry> parse_auto_script(const std::string& script) {
    std::vector<AutoInputEntry> out;
    if (script.empty()) return out;
    std::size_t pos = 0;
    while (pos < script.size()) {
        std::size_t comma = script.find(',', pos);
        if (comma == std::string::npos) comma = script.size();
        const std::string item = script.substr(pos, comma - pos);
        pos = comma + 1;

        const std::size_t c1 = item.find(':');
        if (c1 == std::string::npos) continue;
        const std::size_t c2 = item.find(':', c1 + 1);
        const u64 frame = std::strtoull(item.substr(0, c1).c_str(), nullptr, 10);
        const std::string btn_str = (c2 == std::string::npos) ? item.substr(c1 + 1) : item.substr(c1 + 1, c2 - c1 - 1);
        const u64 dur = (c2 == std::string::npos) ? 8ULL : std::max<u64>(1ULL, std::strtoull(item.substr(c2 + 1).c_str(), nullptr, 10));

        AutoInputEntry e{};
        e.start_frame = frame;
        e.end_frame = frame + dur;
        // Support '+' combos inside token like "X+A"
        std::size_t p = 0;
        while (p < btn_str.size()) {
            std::size_t plus = btn_str.find('+', p);
            if (plus == std::string::npos) plus = btn_str.size();
            e.btn_mask |= parse_button_token(btn_str.substr(p, plus - p), e.lx, e.ly, e.rx, e.ry);
            p = plus + 1;
        }
        out.push_back(e);
    }
    return out;
}

void set_window_title(SDL_Window* window, bool capture) {
    const char* const mouse = capture ? " (Mouse Camera Locked — F1 to release)" : " (click or F1 to lock mouse camera)";
    SDL_SetWindowTitle(window, (std::string(kProductName) + mouse).c_str());
}

void set_mouse_capture_unlocked(SDL_Window* window, bool capture) {
    if (!window) return;
    if (g_in.held) {
        g_in.capture_later = capture;
        return;
    }
    g_in.mouse_captured = capture;
    SDL_SetWindowRelativeMouseMode(window, capture);
    set_window_title(window, capture);
}

void use_gamepad_unlocked(SDL_Gamepad* gp) {
    g_in.gamepad = gp;
    g_in.gamepad_last = true;
}

constexpr struct { SDL_GamepadButton button; u64 npad; } kPadButtons[] = {
    // By their place, which is what matters in a fight: the right one is A of the Switch, B of an Xbox and Circle of a PlayStation
    {SDL_GAMEPAD_BUTTON_EAST, npad_btn::A},
    {SDL_GAMEPAD_BUTTON_SOUTH, npad_btn::B},
    {SDL_GAMEPAD_BUTTON_NORTH, npad_btn::X},
    {SDL_GAMEPAD_BUTTON_WEST, npad_btn::Y},
    {SDL_GAMEPAD_BUTTON_LEFT_STICK, npad_btn::StickL},
    {SDL_GAMEPAD_BUTTON_RIGHT_STICK, npad_btn::StickR},
    {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, npad_btn::L},
    {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, npad_btn::R},
    {SDL_GAMEPAD_BUTTON_START, npad_btn::Plus},
    {SDL_GAMEPAD_BUTTON_BACK, npad_btn::Minus},
    {SDL_GAMEPAD_BUTTON_DPAD_LEFT, npad_btn::Left},
    {SDL_GAMEPAD_BUTTON_DPAD_UP, npad_btn::Up},
    {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, npad_btn::Right},
    {SDL_GAMEPAD_BUTTON_DPAD_DOWN, npad_btn::Down},
};

u64 pad_buttons_down(SDL_Gamepad* gp) {
    u64 down = 0;
    for (const auto& b : kPadButtons) {
        if (SDL_GetGamepadButton(gp, b.button)) down |= b.npad;
    }
    if (SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > 8192) down |= npad_btn::ZL;
    if (SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > 8192) down |= npad_btn::ZR;
    return down;
}

void open_gamepads_unlocked() {
    int count = 0;
    SDL_JoystickID* ids = SDL_GetGamepads(&count);
    for (int i = 0; ids && i < count; ++i) {
        if (SDL_GetGamepadFromID(ids[i])) continue;  // Already open
        SDL_Gamepad* gp = SDL_OpenGamepad(ids[i]);
        if (!gp) continue;
        g_in.gamepads.push_back(gp);
        if (!g_in.gamepad) use_gamepad_unlocked(gp);
        const char* name = SDL_GetGamepadName(gp);
        std::fprintf(stderr, "[b2_input] Connected SDL3 Gamepad: \"%s\"\n", name ? name : "Unknown");
        std::fflush(stderr);
    }
    SDL_free(ids);
}

void close_gamepad_unlocked(SDL_Gamepad* gp) {
    std::erase(g_in.gamepads, gp);
    if (g_in.gamepad == gp) g_in.gamepad = g_in.gamepads.empty() ? nullptr : g_in.gamepads.back();
    SDL_CloseGamepad(gp);
}

// Two buttons change what they do in a menu. One that was already down keeps what it did, or choosing "Return to Game" would
// also punch.
u32 mouse_button_bits(Uint8 button) {
    if (button == SDL_BUTTON_LEFT) return kMouseLeft | kMouseChoose;
    if (button == SDL_BUTTON_RIGHT) return kMouseRight | kMouseBack;
    return button == SDL_BUTTON_MIDDLE ? kMouseMiddle : 0;
}
constexpr u32 kMouseInMenu = kMouseChoose | kMouseBack | kMouseMiddle;

void release_all_unlocked() {
    std::memset(g_in.keys, 0, sizeof(g_in.keys));
    g_in.mouse_buttons = 0;
    g_in.recent = {};
    g_in.unread = {};
}

void set_digital_stick_flags(NpadSnapshot& s) {
    constexpr u64 kAll = npad_btn::StickLLeft | npad_btn::StickLUp | npad_btn::StickLRight | npad_btn::StickLDown |
                         npad_btn::StickRLeft | npad_btn::StickRUp | npad_btn::StickRRight | npad_btn::StickRDown;
    s.buttons &= ~kAll;
    if (s.stick_lx <= -kDigitalThresh) s.buttons |= npad_btn::StickLLeft;
    if (s.stick_lx >=  kDigitalThresh) s.buttons |= npad_btn::StickLRight;
    if (s.stick_ly >=  kDigitalThresh) s.buttons |= npad_btn::StickLUp;
    if (s.stick_ly <= -kDigitalThresh) s.buttons |= npad_btn::StickLDown;

    if (s.stick_rx <= -kDigitalThresh) s.buttons |= npad_btn::StickRLeft;
    if (s.stick_rx >=  kDigitalThresh) s.buttons |= npad_btn::StickRRight;
    if (s.stick_ry >=  kDigitalThresh) s.buttons |= npad_btn::StickRUp;
    if (s.stick_ry <= -kDigitalThresh) s.buttons |= npad_btn::StickRDown;
}

// The stick of the gamepad, or the keys that do the same if they push it farther
void merge_stick(SDL_Gamepad* gp, SDL_GamepadAxis axis_x, SDL_GamepadAxis axis_y, i32& out_x, i32& out_y) {
    float x = static_cast<float>(SDL_GetGamepadAxis(gp, axis_x)) / 32767.0f;
    float y = -static_cast<float>(SDL_GetGamepadAxis(gp, axis_y)) / 32767.0f;  // SDL Y+ is down; Switch Y+ is up
    apply_round_deadzone(x, y);
    const float scale = static_cast<float>(kAxisMax);
    if (std::hypot(x, y) * scale <= std::hypot(static_cast<float>(out_x), static_cast<float>(out_y))) return;
    out_x = static_cast<i32>(std::lround(x * scale));
    out_y = static_cast<i32>(std::lround(y * scale));
}

}  // namespace

InputConfig& input_config() {
    static InputConfig cfg{};
    return cfg;
}

NpadSnapshot map_bayonetta_pc_controls(const bool keys[512], u32 mouse_buttons) {
    NpadSnapshot s{};
    s.attributes = 1u;  // IsConnected

    auto k = [&](int sc) -> bool { return (sc >= 0 && sc < 512) ? keys[sc] : false; };

    // -------------------------------------------------------------------------
    // Official Bayonetta PC Keyboard & Mouse Layout -> Switch Npad (Type A)
    // -------------------------------------------------------------------------
    // Movement (WASD) + Walk modifier (Ctrl)
    float lx = 0.0f, ly = 0.0f;
    if (k(SDL_SCANCODE_A)) lx -= 1.0f;
    if (k(SDL_SCANCODE_D)) lx += 1.0f;
    if (k(SDL_SCANCODE_W)) ly += 1.0f;
    if (k(SDL_SCANCODE_S)) ly -= 1.0f;
    const float lmag = std::sqrt(lx * lx + ly * ly);
    if (lmag > 1.0f) {
        lx /= lmag;
        ly /= lmag;
    }
    const bool walking = k(SDL_SCANCODE_LCTRL) || k(SDL_SCANCODE_RCTRL);
    const float lscale = walking ? static_cast<float>(kWalkAxis) : static_cast<float>(kAxisMax);
    s.stick_lx = static_cast<i32>(std::lround(lx * lscale));
    s.stick_ly = static_cast<i32>(std::lround(ly * lscale));

    // Camera (Home/End/Delete/PageDown). The mouse comes later.
    float rx = 0.0f, ry = 0.0f;
    if (k(SDL_SCANCODE_DELETE))   rx -= 1.0f;
    if (k(SDL_SCANCODE_PAGEDOWN)) rx += 1.0f;
    if (k(SDL_SCANCODE_HOME))     ry += 1.0f;
    if (k(SDL_SCANCODE_END))      ry -= 1.0f;
    const float rmag = std::sqrt(rx * rx + ry * ry);
    if (rmag > 1.0f) {
        rx /= rmag;
        ry /= rmag;
    }
    s.stick_rx = static_cast<i32>(std::lround(rx * static_cast<float>(kAxisMax)));
    s.stick_ry = static_cast<i32>(std::lround(ry * static_cast<float>(kAxisMax)));

    const bool lmb = (mouse_buttons & kMouseLeft) != 0;
    const bool mmb = (mouse_buttons & kMouseMiddle) != 0;
    const bool rmb = (mouse_buttons & kMouseRight) != 0;

    // Combat & Menu Actions matching official Bayonetta PC screenshots
    if (lmb)                                           s.buttons |= npad_btn::X;  // Punch (LMB)
    if (rmb || k(SDL_SCANCODE_RSHIFT))                 s.buttons |= npad_btn::A;  // Kick (RMB / R Shift)
    if (k(SDL_SCANCODE_RETURN) || k(SDL_SCANCODE_KP_ENTER)) s.buttons |= npad_btn::A;  // Ok / Confirm (Enter)
    if (k(SDL_SCANCODE_SPACE) || k(SDL_SCANCODE_BACKSPACE)) s.buttons |= npad_btn::B;  // Jump (Space) / Back
    if (k(SDL_SCANCODE_E) || mmb)                      s.buttons |= npad_btn::Y;  // Action / Shoot (E / MMB)
    if (k(SDL_SCANCODE_R))                             s.buttons |= (npad_btn::X | npad_btn::A);  // Chance / Torture Attack (R)
    if (k(SDL_SCANCODE_F))                             s.buttons |= npad_btn::StickL;  // Gravity Reset (F)
    if (k(SDL_SCANCODE_Q))                             s.buttons |= npad_btn::L;       // Taunt / Umbran Climax (Q)
    if (k(SDL_SCANCODE_COMMA) || k(SDL_SCANCODE_PERIOD)) s.buttons |= npad_btn::R;     // Change Weapon (, / .)
    if (k(SDL_SCANCODE_LALT) || k(SDL_SCANCODE_RALT))  s.buttons |= npad_btn::ZL;      // Lock-On (Alt)
    if (k(SDL_SCANCODE_LSHIFT))                        s.buttons |= npad_btn::ZR;      // Evade (Shift)
    if (k(SDL_SCANCODE_INSERT))                        s.buttons |= npad_btn::StickR;  // Reset Camera (Insert)

    // Items (1=Left, 2=Top, 3=Right, 4=Bottom) + Arrow Keys for Menu Navigation
    if (k(SDL_SCANCODE_1) || k(SDL_SCANCODE_LEFT))     s.buttons |= npad_btn::Left;
    if (k(SDL_SCANCODE_2) || k(SDL_SCANCODE_UP))       s.buttons |= npad_btn::Up;
    if (k(SDL_SCANCODE_3) || k(SDL_SCANCODE_RIGHT))    s.buttons |= npad_btn::Right;
    if (k(SDL_SCANCODE_4) || k(SDL_SCANCODE_DOWN))     s.buttons |= npad_btn::Down;

    // Pressed in a menu
    if (mouse_buttons & kMouseChoose)                  s.buttons |= npad_btn::A;       // Ok (LMB)
    if (mouse_buttons & kMouseBack)                    s.buttons |= npad_btn::B;       // Back (RMB)
    if (k(kMenuKeyR))                                  s.buttons |= npad_btn::X;       // Erase, Combo List... (R)

    // Menus (Tab = Game Menu, Esc = Pause Menu)
    if (k(SDL_SCANCODE_TAB))                           s.buttons |= npad_btn::Minus;
    if (k(SDL_SCANCODE_ESCAPE))                        s.buttons |= npad_btn::Plus;

    set_digital_stick_flags(s);
    return s;
}

void add_mouse_motion(NpadSnapshot& s, float mouse_dx, float mouse_dy, float mouse_speed, bool invert_mouse_y) {
    s.mouse_yaw = mouse_dx * mouse_speed * kDegreesPerStep;
    s.mouse_pitch = mouse_dy * mouse_speed * kDegreesPerStep * (invert_mouse_y ? 1.0f : -1.0f);  // Mouse up is dy < 0
    s.mouse_on_stick = (s.mouse_yaw != 0 || s.mouse_pitch != 0) && s.stick_rx == 0 && s.stick_ry == 0;
    if (!s.mouse_on_stick) return;
    const auto axis = [](float degrees) {
        if (degrees == 0) return 0;
        const float push = std::min(kGameDeadzone + (1.0f - kGameDeadzone) * std::fabs(degrees) / kFullStickDegrees, 1.0f);
        return static_cast<i32>(std::lround(std::copysign(push, degrees) * static_cast<float>(kAxisMax)));
    };
    s.stick_rx = axis(s.mouse_yaw);
    s.stick_ry = axis(s.mouse_pitch);
}

// Only for sticks that do not come back to the exact middle: the game has a larger one of its own. The two axes go together, or a
// small movement to one side would lose the other one, and a full diagonal would no longer be full.
void apply_round_deadzone(float& x, float& y) {
    constexpr float kDeadzone = 0.08f;
    const float size = std::hypot(x, y);
    const float wanted = size <= kDeadzone ? 0.0f : std::min((size - kDeadzone) / (1.0f - kDeadzone), 1.0f);
    const float scale = size > 0 ? wanted / size : 0.0f;
    x *= scale;
    y *= scale;
}

u64 eval_auto_input_script(const std::string& script, u64 frame_number,
                           i32& out_lx, i32& out_ly, i32& out_rx, i32& out_ry) {
    out_lx = out_ly = out_rx = out_ry = 0;
    const auto entries = parse_auto_script(script);
    u64 mask = 0;
    for (const auto& e : entries) {
        if (frame_number >= e.start_frame && frame_number < e.end_frame) {
            mask |= e.btn_mask;
            if (e.lx) out_lx = e.lx;
            if (e.ly) out_ly = e.ly;
            if (e.rx) out_rx = e.rx;
            if (e.ry) out_ry = e.ry;
        }
    }
    return mask;
}

void input_init(SDL_Window* window) {
    std::lock_guard<std::mutex> lk(g_in.mtx);
    release_all_unlocked();
    g_in.taken = true;
    g_in.menu = false;
    g_in.gamepad_last = false;
    g_in.since_menu = 1000;
    g_in.mouse_captured = false;
    g_in.parsed_script = input_config().auto_input_script;
    g_in.script_entries = parse_auto_script(g_in.parsed_script);
    if (window) {
        open_gamepads_unlocked();
        set_window_title(window, false);
    }
}

void input_shutdown() {
    std::lock_guard<std::mutex> lk(g_in.mtx);
    while (!g_in.gamepads.empty()) close_gamepad_unlocked(g_in.gamepads.back());
}

void input_hold(bool held, SDL_Window* window) {
    std::lock_guard<std::mutex> lk(g_in.mtx);
    if (g_in.held == held) return;
    release_all_unlocked();
    if (held) {
        const bool captured = g_in.mouse_captured;
        if (captured) set_mouse_capture_unlocked(window, false);
        if (window) SDL_SetWindowTitle(window, kProductName);
        if (g_in.gamepad) SDL_RumbleGamepad(g_in.gamepad, 0, 0, 0);
        g_in.held = true;
        g_in.capture_later = captured;
        return;
    }
    g_in.held = false;
    int count = 0;
    const bool* const down = SDL_GetKeyboardState(&count);
    for (int sc = 0; sc < 512; ++sc) g_in.ignored_keys[sc] = window && sc < count && down[sc];
    g_in.ignored_pad = ~u64{0};  // What is not down leaves it with the next picture
    set_mouse_capture_unlocked(window, g_in.capture_later);
}

void input_handle_sdl_event(const SDL_Event& ev, SDL_Window* window) {
    std::lock_guard<std::mutex> lk(g_in.mtx);
    switch (ev.type) {
        case SDL_EVENT_KEY_DOWN: {
            int sc = static_cast<int>(ev.key.scancode);
            if (sc < 0 || sc >= 512 || g_in.held) break;
            if (g_in.ignored_keys[sc] && ev.key.repeat) break;
            g_in.ignored_keys[sc] = false;
            if (sc == SDL_SCANCODE_R && !g_in.keys[sc] && (g_in.menu || g_in.keys[kMenuKeyR])) sc = kMenuKeyR;
            g_in.keys[sc] = true;
            if (ev.key.repeat) break;
            g_in.recent.keys[sc] = true;
            if (sc == SDL_SCANCODE_F1) set_mouse_capture_unlocked(window, !g_in.mouse_captured);
            break;
        }
        case SDL_EVENT_KEY_UP: {
            const int sc = static_cast<int>(ev.key.scancode);
            if (sc >= 0 && sc < 512) g_in.keys[sc] = false;
            if (sc == SDL_SCANCODE_R) g_in.keys[kMenuKeyR] = false;
            break;
        }
        case SDL_EVENT_MOUSE_BUTTON_DOWN: {
            if (g_in.held) break;
            // The mouse buttons are Punch/Kick/Shoot: with a free cursor, attacking can hit the close button. The click that
            // locks it is only for that.
            if (window && !g_in.mouse_captured) {
                set_mouse_capture_unlocked(window, true);
                break;
            }
            const u32 bits = mouse_button_bits(ev.button.button) & (g_in.menu ? kMouseInMenu : ~(kMouseChoose | kMouseBack));
            g_in.mouse_buttons |= bits;
            g_in.recent.mouse_buttons |= bits;
            break;
        }
        case SDL_EVENT_MOUSE_BUTTON_UP:
            g_in.mouse_buttons &= ~mouse_button_bits(ev.button.button);
            break;
        case SDL_EVENT_MOUSE_MOTION:
            if (g_in.mouse_captured) {
                g_in.recent.mouse_x += ev.motion.xrel;
                g_in.recent.mouse_y += ev.motion.yrel;
            }
            break;
        case SDL_EVENT_WINDOW_FOCUS_LOST:
            release_all_unlocked();
            if (g_in.mouse_captured || g_in.held) set_mouse_capture_unlocked(window, false);
            break;
        case SDL_EVENT_WINDOW_FOCUS_GAINED:
        case SDL_EVENT_WINDOW_ENTER_FULLSCREEN: {
            // Over the whole monitor the cursor has nothing to click. A window may be about to be moved or closed.
            const SDL_WindowFlags needed = ev.type == SDL_EVENT_WINDOW_FOCUS_GAINED ? SDL_WINDOW_FULLSCREEN : SDL_WINDOW_INPUT_FOCUS;
            if ((SDL_GetWindowFlags(window) & needed) != 0 && !g_in.mouse_captured) set_mouse_capture_unlocked(window, true);
            break;
        }
        case SDL_EVENT_GAMEPAD_ADDED:
            open_gamepads_unlocked();
            break;
        case SDL_EVENT_GAMEPAD_REMOVED:
            if (SDL_Gamepad* gp = SDL_GetGamepadFromID(ev.gdevice.which)) {
                close_gamepad_unlocked(gp);
                std::fprintf(stderr, "[b2_input] SDL3 Gamepad disconnected.\n");
                std::fflush(stderr);
            }
            break;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
            if (SDL_Gamepad* gp = SDL_GetGamepadFromID(ev.gbutton.which)) {
                use_gamepad_unlocked(gp);
                if (g_in.held) break;
                for (const auto& b : kPadButtons) {
                    if (b.button == ev.gbutton.button) g_in.recent.pad_buttons |= b.npad;
                }
            }
            break;
        case SDL_EVENT_GAMEPAD_AXIS_MOTION:
            if (std::abs(int{ev.gaxis.value}) >= kDigitalThresh) {
                if (SDL_Gamepad* gp = SDL_GetGamepadFromID(ev.gaxis.which)) use_gamepad_unlocked(gp);
            }
            break;
        default:
            break;
    }
}

void input_end_frame(u64 frame_number, SDL_Window* window) {
    std::lock_guard<std::mutex> lk(g_in.mtx);
    const auto& cfg = input_config();
    if (cfg.auto_input_script != g_in.parsed_script) {
        g_in.parsed_script = cfg.auto_input_script;
        g_in.script_entries = parse_auto_script(g_in.parsed_script);
    }

    // What the game has not read yet stays, but not for long: it may be loading, and does not want what was pressed meanwhile
    constexpr int kLongestWait = 6;
    if (std::exchange(g_in.taken, false)) g_in.waiting = 0;
    if (g_in.waiting == 0 || g_in.waiting > kLongestWait) g_in.unread = {};
    ++g_in.waiting;
    const Actions recent = std::exchange(g_in.recent, {});
    constexpr float kMouseTouched = 8;  // Steps of the mouse in a picture. A controller on the same table can make it move less.
    if (recent.mouse_buttons != 0 || std::ranges::find(recent.keys, true) != std::end(recent.keys) || std::hypot(recent.mouse_x, recent.mouse_y) >= kMouseTouched) g_in.gamepad_last = false;
    g_in.since_menu = g_in.menu ? 0 : g_in.since_menu + 1;
    Actions& actions = g_in.unread;
    bool keys[512];
    for (int sc = 0; sc < 512; ++sc) {
        actions.keys[sc] |= recent.keys[sc];
        keys[sc] = g_in.keys[sc] || actions.keys[sc];
    }
    actions.mouse_buttons |= recent.mouse_buttons;
    actions.pad_buttons |= recent.pad_buttons;
    actions.mouse_x += recent.mouse_x;
    actions.mouse_y += recent.mouse_y;

    // 1. Keyboard + Mouse buttons mapped to official Bayonetta PC layout
    NpadSnapshot snap = map_bayonetta_pc_controls(keys, g_in.mouse_buttons | actions.mouse_buttons);

    // 2. Merge live SDL3 Gamepad state (if connected), and then the movement of the mouse
    snap.buttons |= actions.pad_buttons;
    if (window && g_in.gamepad && !g_in.held) {
        SDL_Gamepad* gp = g_in.gamepad;
        const u64 down = pad_buttons_down(gp);
        g_in.ignored_pad &= down;
        snap.buttons |= down & ~g_in.ignored_pad;
        merge_stick(gp, SDL_GAMEPAD_AXIS_LEFTX, SDL_GAMEPAD_AXIS_LEFTY, snap.stick_lx, snap.stick_ly);
        merge_stick(gp, SDL_GAMEPAD_AXIS_RIGHTX, SDL_GAMEPAD_AXIS_RIGHTY, snap.stick_rx, snap.stick_ry);
    }
    add_mouse_motion(snap, actions.mouse_x, actions.mouse_y, cfg.mouse_speed, cfg.invert_mouse_y);

    // 3. Merge optional scripted auto-inputs (for automated headless testing)
    for (const auto& e : g_in.script_entries) {
        if (frame_number >= e.start_frame && frame_number < e.end_frame) {
            snap.buttons |= e.btn_mask;
            if (e.lx) snap.stick_lx = e.lx;
            if (e.ly) snap.stick_ly = e.ly;
            if (e.rx) snap.stick_rx = e.rx;
            if (e.ry) snap.stick_ry = e.ry;
        }
    }

    set_digital_stick_flags(snap);
    snap.sampling_number = g_in.sample_counter.fetch_add(1, std::memory_order_relaxed);
    g_in.latest = snap;

    // 4. Mirror raw USB HID keyboard scancodes (0..255) for nn::hid::GetKeyboardState
    std::memset(g_in.kbd_bitmap, 0, sizeof(g_in.kbd_bitmap));
    for (int sc = 0; sc < 256; ++sc) {
        if (g_in.keys[sc]) {
            g_in.kbd_bitmap[sc / 64] |= (1ULL << (sc % 64));
        }
    }
}

static NpadSnapshot snapshot_unlocked() {
    NpadSnapshot s = g_in.latest;
    if (s.sampling_number == 0) {
        s.sampling_number = g_in.sample_counter.fetch_add(1, std::memory_order_relaxed);
        s.attributes = 1u;
    }
    return s;
}

NpadSnapshot input_get_npad_snapshot() {
    std::lock_guard<std::mutex> lk(g_in.mtx);
    return snapshot_unlocked();
}

NpadSnapshot input_take_npad_snapshot() {
    std::lock_guard<std::mutex> lk(g_in.mtx);
    const NpadSnapshot s = snapshot_unlocked();
    g_in.taken = true;
    g_in.latest.mouse_yaw = g_in.latest.mouse_pitch = 0;  // A camera must not turn twice for the same movement
    return s;
}

void input_set_menu(bool open) {
    std::lock_guard<std::mutex> lk(g_in.mtx);
    g_in.menu = open;
}

ButtonSet input_button_set(ButtonIcons chosen) {
    std::lock_guard<std::mutex> lk(g_in.mtx);
    constexpr int kMenuFades = 30;  // A menu is still seen for this many pictures after it closes
    const ButtonSet keyboard = g_in.since_menu < kMenuFades ? ButtonSet::KeyboardInMenu : ButtonSet::Keyboard;
    switch (chosen) {
        case ButtonIcons::Original: return ButtonSet::Switch;
        case ButtonIcons::Keyboard: return keyboard;
        case ButtonIcons::PlayStation: return ButtonSet::PlayStation;
        case ButtonIcons::Xbox: return ButtonSet::Xbox;
        case ButtonIcons::Auto: break;
    }
    if (!g_in.gamepad || !g_in.gamepad_last) return keyboard;
    switch (SDL_GetGamepadType(g_in.gamepad)) {
        case SDL_GAMEPAD_TYPE_PS3: case SDL_GAMEPAD_TYPE_PS4: case SDL_GAMEPAD_TYPE_PS5: return ButtonSet::PlayStation;
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO: case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT: case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR:
        case SDL_GAMEPAD_TYPE_GAMECUBE: return ButtonSet::Switch;
        default: return ButtonSet::Xbox;  // Almost all the others have its letters
    }
}

void input_get_keyboard_bitmap(u64 out_bits[4]) {
    std::lock_guard<std::mutex> lk(g_in.mtx);
    std::memcpy(out_bits, g_in.kbd_bitmap, sizeof(g_in.kbd_bitmap));
}

void input_set_rumble(float low_amp, float high_amp) {
    std::lock_guard<std::mutex> lk(g_in.mtx);
    if (!g_in.gamepad || g_in.held) return;
    const Uint16 lo = static_cast<Uint16>(std::clamp(low_amp, 0.0f, 1.0f) * 65535.0f);
    const Uint16 hi = static_cast<Uint16>(std::clamp(high_amp, 0.0f, 1.0f) * 65535.0f);
    SDL_RumbleGamepad(g_in.gamepad, lo, hi, 100);
}

}  // namespace b2::platform
