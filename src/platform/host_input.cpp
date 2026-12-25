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
#include <vector>

namespace b2::platform {

namespace {

constexpr i32 kAxisMax = 32767;
constexpr i32 kWalkAxis = 14745;      // ~45% stick when holding Walk (Ctrl)
constexpr i32 kDigitalThresh = 16384; // Threshold for StickL/StickR digital flags

struct AutoInputEntry {
    u64 start_frame = 0;
    u64 end_frame = 0;
    u64 btn_mask = 0;
    i32 lx = 0, ly = 0, rx = 0, ry = 0;
};

struct HostInputState {
    std::mutex mtx;
    bool keys[512]{};
    u32 mouse_buttons = 0;  // bit0=LMB, bit1=MMB, bit2=RMB
    float mouse_accum_x = 0.0f;
    float mouse_accum_y = 0.0f;
    bool mouse_captured = false;

    SDL_Gamepad* gamepad = nullptr;
    SDL_JoystickID gamepad_id = 0;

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
    if (tok == "R" || tok == "LOCKON") return npad_btn::R;
    if (tok == "ZL" || tok == "WEAPON") return npad_btn::ZL;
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

i32 apply_deadzone(Sint16 raw, float deadzone = 0.12f) {
    const float v = std::clamp(static_cast<float>(raw) / 32767.0f, -1.0f, 1.0f);
    if (std::fabs(v) < deadzone) return 0;
    const float scaled = (std::fabs(v) - deadzone) / (1.0f - deadzone);
    return static_cast<i32>(std::clamp(std::copysign(scaled, v) * static_cast<float>(kAxisMax),
                                       static_cast<float>(-kAxisMax), static_cast<float>(kAxisMax)));
}

void set_window_title(SDL_Window* window, bool capture) {
    const char* const mouse = capture ? " (Mouse Camera Locked — F1 to release)" : " (click or F1 to lock mouse camera)";
    SDL_SetWindowTitle(window, (std::string(kProductName) + mouse).c_str());
}

void set_mouse_capture_unlocked(SDL_Window* window, bool capture) {
    if (!window) return;
    g_in.mouse_captured = capture;
    SDL_SetWindowRelativeMouseMode(window, capture);
    set_window_title(window, capture);
}

void try_open_first_gamepad_unlocked() {
    if (g_in.gamepad) return;
    int count = 0;
    SDL_JoystickID* ids = SDL_GetGamepads(&count);
    if (ids) {
        for (int i = 0; i < count; ++i) {
            SDL_Gamepad* gp = SDL_OpenGamepad(ids[i]);
            if (gp) {
                g_in.gamepad = gp;
                g_in.gamepad_id = ids[i];
                const char* name = SDL_GetGamepadName(gp);
                std::fprintf(stderr, "[b2_input] Connected SDL3 Gamepad: \"%s\"\n", name ? name : "Unknown");
                std::fflush(stderr);
                break;
            }
        }
        SDL_free(ids);
    }
}

void add_digital_stick_flags(NpadSnapshot& s) {
    if (s.stick_lx <= -kDigitalThresh) s.buttons |= npad_btn::StickLLeft;
    if (s.stick_lx >=  kDigitalThresh) s.buttons |= npad_btn::StickLRight;
    if (s.stick_ly >=  kDigitalThresh) s.buttons |= npad_btn::StickLUp;
    if (s.stick_ly <= -kDigitalThresh) s.buttons |= npad_btn::StickLDown;

    if (s.stick_rx <= -kDigitalThresh) s.buttons |= npad_btn::StickRLeft;
    if (s.stick_rx >=  kDigitalThresh) s.buttons |= npad_btn::StickRRight;
    if (s.stick_ry >=  kDigitalThresh) s.buttons |= npad_btn::StickRUp;
    if (s.stick_ry <= -kDigitalThresh) s.buttons |= npad_btn::StickRDown;
}

}  // namespace

InputConfig& input_config() {
    static InputConfig cfg{};
    return cfg;
}

NpadSnapshot map_bayonetta_pc_controls(
    const bool keys[512],
    u32 mouse_buttons,
    float mouse_dx,
    float mouse_dy,
    float mouse_sens,
    bool invert_mouse_y) {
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

    // Camera (Mouse motion + Home/End/Delete/PageDown)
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
    // Scale mouse pixels/frame into normalized [-1..+1] right-stick deflection
    const float mscale = 0.045f * std::max(0.1f, mouse_sens);
    rx = std::clamp(rx + mouse_dx * mscale, -1.0f, 1.0f);
    const float my_sign = invert_mouse_y ? 1.0f : -1.0f;  // Mouse up (dy < 0) -> Camera up (+Y)
    ry = std::clamp(ry + mouse_dy * mscale * my_sign, -1.0f, 1.0f);
    s.stick_rx = static_cast<i32>(std::lround(rx * static_cast<float>(kAxisMax)));
    s.stick_ry = static_cast<i32>(std::lround(ry * static_cast<float>(kAxisMax)));

    const bool lmb = (mouse_buttons & 1u) != 0;
    const bool mmb = (mouse_buttons & 2u) != 0;
    const bool rmb = (mouse_buttons & 4u) != 0;

    // Combat & Menu Actions matching official Bayonetta PC screenshots
    if (lmb)                                           s.buttons |= npad_btn::X;  // Punch (LMB)
    if (rmb || k(SDL_SCANCODE_RSHIFT))                 s.buttons |= npad_btn::A;  // Kick (RMB / R Shift)
    if (k(SDL_SCANCODE_RETURN) || k(SDL_SCANCODE_KP_ENTER)) s.buttons |= npad_btn::A;  // Ok / Confirm (Enter)
    if (k(SDL_SCANCODE_SPACE) || k(SDL_SCANCODE_BACKSPACE)) s.buttons |= npad_btn::B;  // Jump (Space) / Back
    if (k(SDL_SCANCODE_E) || mmb)                      s.buttons |= npad_btn::Y;  // Action / Shoot (E / MMB)
    if (k(SDL_SCANCODE_R))                             s.buttons |= (npad_btn::X | npad_btn::A);  // Chance / Torture Attack (R)
    if (k(SDL_SCANCODE_F))                             s.buttons |= npad_btn::StickL;  // Gravity Reset (F)
    if (k(SDL_SCANCODE_Q))                             s.buttons |= npad_btn::L;       // Taunt / Umbran Climax (Q)
    if (k(SDL_SCANCODE_COMMA) || k(SDL_SCANCODE_PERIOD)) s.buttons |= npad_btn::ZL;    // Change Weapon (, / .)
    if (k(SDL_SCANCODE_LALT) || k(SDL_SCANCODE_RALT))  s.buttons |= npad_btn::R;       // Lock-On (Alt)
    if (k(SDL_SCANCODE_LSHIFT))                        s.buttons |= npad_btn::ZR;      // Evade (Shift)
    if (k(SDL_SCANCODE_INSERT))                        s.buttons |= npad_btn::StickR;  // Reset Camera (Insert)

    // Items (1=Left, 2=Top, 3=Right, 4=Bottom) + Arrow Keys for Menu Navigation
    if (k(SDL_SCANCODE_1) || k(SDL_SCANCODE_LEFT))     s.buttons |= npad_btn::Left;
    if (k(SDL_SCANCODE_2) || k(SDL_SCANCODE_UP))       s.buttons |= npad_btn::Up;
    if (k(SDL_SCANCODE_3) || k(SDL_SCANCODE_RIGHT))    s.buttons |= npad_btn::Right;
    if (k(SDL_SCANCODE_4) || k(SDL_SCANCODE_DOWN))     s.buttons |= npad_btn::Down;

    // Menus (Tab = Game Menu, Esc = Pause Menu)
    if (k(SDL_SCANCODE_TAB))                           s.buttons |= npad_btn::Minus;
    if (k(SDL_SCANCODE_ESCAPE))                        s.buttons |= npad_btn::Plus;

    add_digital_stick_flags(s);
    return s;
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
    std::memset(g_in.keys, 0, sizeof(g_in.keys));
    g_in.mouse_buttons = 0;
    g_in.mouse_accum_x = 0.0f;
    g_in.mouse_accum_y = 0.0f;
    g_in.mouse_captured = false;
    g_in.parsed_script = input_config().auto_input_script;
    g_in.script_entries = parse_auto_script(g_in.parsed_script);
    if (window) {
        try_open_first_gamepad_unlocked();
        set_window_title(window, false);
    }
}

void input_shutdown() {
    std::lock_guard<std::mutex> lk(g_in.mtx);
    if (g_in.gamepad) {
        SDL_CloseGamepad(g_in.gamepad);
        g_in.gamepad = nullptr;
        g_in.gamepad_id = 0;
    }
}

void input_handle_sdl_event(const SDL_Event& ev, SDL_Window* window) {
    std::lock_guard<std::mutex> lk(g_in.mtx);
    switch (ev.type) {
        case SDL_EVENT_KEY_DOWN: {
            const int sc = static_cast<int>(ev.key.scancode);
            if (sc >= 0 && sc < 512) g_in.keys[sc] = true;
            if (!ev.key.repeat && ev.key.scancode == SDL_SCANCODE_F1) {
                set_mouse_capture_unlocked(window, !g_in.mouse_captured);
            } else if (!ev.key.repeat && ev.key.scancode == SDL_SCANCODE_ESCAPE && g_in.mouse_captured) {
                set_mouse_capture_unlocked(window, false);
            }
            break;
        }
        case SDL_EVENT_KEY_UP: {
            const int sc = static_cast<int>(ev.key.scancode);
            if (sc >= 0 && sc < 512) g_in.keys[sc] = false;
            break;
        }
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
            // The mouse buttons are Punch/Kick/Shoot: with a free cursor, attacking can hit the close button.
            if (!g_in.mouse_captured) set_mouse_capture_unlocked(window, true);
            if (ev.button.button == SDL_BUTTON_LEFT)   g_in.mouse_buttons |= 1u;
            if (ev.button.button == SDL_BUTTON_MIDDLE) g_in.mouse_buttons |= 2u;
            if (ev.button.button == SDL_BUTTON_RIGHT)  g_in.mouse_buttons |= 4u;
            break;
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (ev.button.button == SDL_BUTTON_LEFT)   g_in.mouse_buttons &= ~1u;
            if (ev.button.button == SDL_BUTTON_MIDDLE) g_in.mouse_buttons &= ~2u;
            if (ev.button.button == SDL_BUTTON_RIGHT)  g_in.mouse_buttons &= ~4u;
            break;
        case SDL_EVENT_MOUSE_MOTION:
            if (g_in.mouse_captured) {
                g_in.mouse_accum_x += ev.motion.xrel;
                g_in.mouse_accum_y += ev.motion.yrel;
            }
            break;
        case SDL_EVENT_WINDOW_FOCUS_LOST:
            std::memset(g_in.keys, 0, sizeof(g_in.keys));
            g_in.mouse_buttons = 0;
            if (g_in.mouse_captured) set_mouse_capture_unlocked(window, false);
            break;
        case SDL_EVENT_GAMEPAD_ADDED:
            try_open_first_gamepad_unlocked();
            break;
        case SDL_EVENT_GAMEPAD_REMOVED:
            if (g_in.gamepad && ev.gdevice.which == g_in.gamepad_id) {
                SDL_CloseGamepad(g_in.gamepad);
                g_in.gamepad = nullptr;
                g_in.gamepad_id = 0;
                std::fprintf(stderr, "[b2_input] SDL3 Gamepad disconnected.\n");
                std::fflush(stderr);
                try_open_first_gamepad_unlocked();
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

    // 1. Keyboard + Mouse mapped to official Bayonetta PC layout
    const float mdx = g_in.mouse_accum_x;
    const float mdy = g_in.mouse_accum_y;
    g_in.mouse_accum_x = 0.0f;
    g_in.mouse_accum_y = 0.0f;

    NpadSnapshot snap = map_bayonetta_pc_controls(
        g_in.keys, g_in.mouse_buttons, mdx, mdy, cfg.mouse_sensitivity, cfg.invert_mouse_y);

    // 2. Merge live SDL3 Gamepad state (if connected)
    if (window && g_in.gamepad) {
        SDL_Gamepad* gp = g_in.gamepad;
        if (SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_EAST))           snap.buttons |= npad_btn::A;
        if (SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_SOUTH))          snap.buttons |= npad_btn::B;
        if (SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_NORTH))          snap.buttons |= npad_btn::X;
        if (SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_WEST))           snap.buttons |= npad_btn::Y;
        if (SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_LEFT_STICK))     snap.buttons |= npad_btn::StickL;
        if (SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_RIGHT_STICK))    snap.buttons |= npad_btn::StickR;
        if (SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER))  snap.buttons |= npad_btn::L;
        if (SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER)) snap.buttons |= npad_btn::R;
        if (SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_START))          snap.buttons |= npad_btn::Plus;
        if (SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_BACK))           snap.buttons |= npad_btn::Minus;
        if (SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_DPAD_LEFT))      snap.buttons |= npad_btn::Left;
        if (SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_DPAD_UP))        snap.buttons |= npad_btn::Up;
        if (SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_DPAD_RIGHT))     snap.buttons |= npad_btn::Right;
        if (SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_DPAD_DOWN))      snap.buttons |= npad_btn::Down;

        if (SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > 8192)  snap.buttons |= npad_btn::ZL;
        if (SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > 8192) snap.buttons |= npad_btn::ZR;

        const i32 glx = apply_deadzone(SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_LEFTX));
        const i32 gly = -apply_deadzone(SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_LEFTY));   // SDL Y+ is down; Switch Y+ is up
        const i32 grx = apply_deadzone(SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_RIGHTX));
        const i32 gry = -apply_deadzone(SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_RIGHTY));

        if (std::abs(glx) > std::abs(snap.stick_lx)) snap.stick_lx = glx;
        if (std::abs(gly) > std::abs(snap.stick_ly)) snap.stick_ly = gly;
        if (std::abs(grx) > std::abs(snap.stick_rx)) snap.stick_rx = grx;
        if (std::abs(gry) > std::abs(snap.stick_ry)) snap.stick_ry = gry;
    }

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

    add_digital_stick_flags(snap);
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

NpadSnapshot input_get_npad_snapshot() {
    std::lock_guard<std::mutex> lk(g_in.mtx);
    NpadSnapshot s = g_in.latest;
    if (s.sampling_number == 0) {
        s.sampling_number = g_in.sample_counter.fetch_add(1, std::memory_order_relaxed);
        s.attributes = 1u;
    }
    return s;
}

void input_get_keyboard_bitmap(u64 out_bits[4]) {
    std::lock_guard<std::mutex> lk(g_in.mtx);
    std::memcpy(out_bits, g_in.kbd_bitmap, sizeof(g_in.kbd_bitmap));
}

void input_set_rumble(float low_amp, float high_amp) {
    std::lock_guard<std::mutex> lk(g_in.mtx);
    if (!g_in.gamepad) return;
    const Uint16 lo = static_cast<Uint16>(std::clamp(low_amp, 0.0f, 1.0f) * 65535.0f);
    const Uint16 hi = static_cast<Uint16>(std::clamp(high_amp, 0.0f, 1.0f) * 65535.0f);
    SDL_RumbleGamepad(g_in.gamepad, lo, hi, 100);
}

}  // namespace b2::platform
