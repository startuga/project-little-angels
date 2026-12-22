#include "platform/host_audio.hpp"
#include "platform/host_input.hpp"

#include <SDL3/SDL.h>
#include <windows.h>

#include <cmath>
#include <cstdio>
#include <cstring>

namespace {

int g_fails = 0;

void check(bool cond, const char* expr, int line) {
    if (!cond) {
        std::fprintf(stderr, "FAIL (line %d): %s\n", line, expr);
        ++g_fails;
    }
}
#define CHECK(x) check((x), #x, __LINE__)

void test_bayonetta_pc_keyboard_mouse_bindings() {
    using namespace b2::platform;
    bool keys[512]{};

    // 1. Movement WASD + Diagonal Normalization + Walk (Ctrl)
    keys[SDL_SCANCODE_W] = true;
    auto s = map_bayonetta_pc_controls(keys, 0, 0.0f, 0.0f, 1.0f, false);
    CHECK(s.stick_lx == 0 && s.stick_ly == 32767);
    CHECK((s.buttons & npad_btn::StickLUp) != 0);

    keys[SDL_SCANCODE_D] = true;
    s = map_bayonetta_pc_controls(keys, 0, 0.0f, 0.0f, 1.0f, false);
    const double diag = std::sqrt(double(s.stick_lx) * s.stick_lx + double(s.stick_ly) * s.stick_ly);
    CHECK(diag > 32700.0 && diag <= 32768.0);

    keys[SDL_SCANCODE_LCTRL] = true;  // Walk modifier scales stick to ~45%
    s = map_bayonetta_pc_controls(keys, 0, 0.0f, 0.0f, 1.0f, false);
    const double walk_mag = std::sqrt(double(s.stick_lx) * s.stick_lx + double(s.stick_ly) * s.stick_ly);
    CHECK(walk_mag > 14000.0 && walk_mag < 15500.0);

    // 2. Combat bindings from official Bayonetta PC screenshots
    std::memset(keys, 0, sizeof(keys));
    CHECK((map_bayonetta_pc_controls(keys, 1u, 0, 0, 1, false).buttons & npad_btn::X) != 0);  // LMB = Punch (X)
    CHECK((map_bayonetta_pc_controls(keys, 4u, 0, 0, 1, false).buttons & npad_btn::A) != 0);  // RMB = Kick (A)
    CHECK((map_bayonetta_pc_controls(keys, 2u, 0, 0, 1, false).buttons & npad_btn::Y) != 0);  // MMB = Action (Y)

    auto test_key = [&](int sc, b2::u64 expected) {
        std::memset(keys, 0, sizeof(keys));
        keys[sc] = true;
        const auto res = map_bayonetta_pc_controls(keys, 0, 0, 0, 1.0f, false);
        CHECK((res.buttons & expected) == expected);
    };

    test_key(SDL_SCANCODE_RETURN,    npad_btn::A);                     // Enter = Ok / Confirm
    test_key(SDL_SCANCODE_RSHIFT,    npad_btn::A);                     // R Shift = Kick (A)
    test_key(SDL_SCANCODE_SPACE,     npad_btn::B);                     // Space = Jump (B)
    test_key(SDL_SCANCODE_E,         npad_btn::Y);                     // E = Action (Y)
    test_key(SDL_SCANCODE_R,         npad_btn::X | npad_btn::A);       // R = Chance Attack (X+A)
    test_key(SDL_SCANCODE_F,         npad_btn::StickL);                // F = Gravity Reset (L3)
    test_key(SDL_SCANCODE_Q,         npad_btn::L);                     // Q = Taunt / Umbran Climax (L)
    test_key(SDL_SCANCODE_COMMA,     npad_btn::ZL);                    // , = Change Weapon (ZL)
    test_key(SDL_SCANCODE_PERIOD,    npad_btn::ZL);                    // . = Change Weapon (ZL)
    test_key(SDL_SCANCODE_LALT,      npad_btn::R);                     // Alt = Lock-On (R)
    test_key(SDL_SCANCODE_LSHIFT,    npad_btn::ZR);                    // Shift = Evade (ZR)
    test_key(SDL_SCANCODE_INSERT,    npad_btn::StickR);                // Insert = Reset Camera (R3)
    test_key(SDL_SCANCODE_1,         npad_btn::Left);                  // 1 = Use Item (Left)
    test_key(SDL_SCANCODE_2,         npad_btn::Up);                    // 2 = Use Item (Top)
    test_key(SDL_SCANCODE_3,         npad_btn::Right);                 // 3 = Use Item (Right)
    test_key(SDL_SCANCODE_TAB,       npad_btn::Minus);                 // Tab = Game Menu (Minus)
    test_key(SDL_SCANCODE_ESCAPE,    npad_btn::Plus);                  // Esc = Pause Menu (Plus)

    // 3. Camera keyboard keys (Home/End/Delete/PageDown) + Mouse motion
    std::memset(keys, 0, sizeof(keys));
    keys[SDL_SCANCODE_HOME] = true;
    CHECK(map_bayonetta_pc_controls(keys, 0, 0, 0, 1.0f, false).stick_ry == 32767);
    keys[SDL_SCANCODE_HOME] = false;
    keys[SDL_SCANCODE_END] = true;
    CHECK(map_bayonetta_pc_controls(keys, 0, 0, 0, 1.0f, false).stick_ry == -32767);
    keys[SDL_SCANCODE_END] = false;
    keys[SDL_SCANCODE_DELETE] = true;
    CHECK(map_bayonetta_pc_controls(keys, 0, 0, 0, 1.0f, false).stick_rx == -32767);
    keys[SDL_SCANCODE_DELETE] = false;
    keys[SDL_SCANCODE_PAGEDOWN] = true;
    CHECK(map_bayonetta_pc_controls(keys, 0, 0, 0, 1.0f, false).stick_rx == 32767);
    keys[SDL_SCANCODE_PAGEDOWN] = false;

    const auto m_norm = map_bayonetta_pc_controls(keys, 0, 10.0f, -10.0f, 1.0f, false);
    CHECK(m_norm.stick_rx > 0 && m_norm.stick_ry > 0);
    const auto m_inv = map_bayonetta_pc_controls(keys, 0, 10.0f, -10.0f, 1.0f, true);
    CHECK(m_inv.stick_rx > 0 && m_inv.stick_ry < 0);
}

void test_auto_input_script() {
    using namespace b2::platform;
    b2::i32 lx = 0, ly = 0, rx = 0, ry = 0;
    const std::string script = "100:A:10,120:X+A:5,150:W:8";
    CHECK(eval_auto_input_script(script, 99, lx, ly, rx, ry) == 0);
    CHECK(eval_auto_input_script(script, 105, lx, ly, rx, ry) == npad_btn::A);
    CHECK(eval_auto_input_script(script, 110, lx, ly, rx, ry) == 0);
    CHECK(eval_auto_input_script(script, 122, lx, ly, rx, ry) == (npad_btn::X | npad_btn::A));
    CHECK(eval_auto_input_script(script, 152, lx, ly, rx, ry) == npad_btn::StickLUp);
    CHECK(ly == 32767);
}

// Attacking with a free cursor could hit the window close button and end the game in the middle of a fight.
void test_click_locks_mouse() {
    using namespace b2::platform;
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    CHECK(SDL_Init(SDL_INIT_VIDEO));
    SDL_Window* window = SDL_CreateWindow("test", 64, 64, SDL_WINDOW_HIDDEN);
    CHECK(window != nullptr);
    input_init(window);

    SDL_Event motion{};
    motion.type = SDL_EVENT_MOUSE_MOTION;
    motion.motion.xrel = 200.0f;
    const auto camera_x = [&] {
        input_handle_sdl_event(motion, window);
        input_end_frame(1, window);
        return input_get_npad_snapshot().stick_rx;
    };
    CHECK(!SDL_GetWindowRelativeMouseMode(window));
    CHECK(camera_x() == 0);

    SDL_Event click{};
    click.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    click.button.button = SDL_BUTTON_LEFT;
    input_handle_sdl_event(click, window);
    CHECK(SDL_GetWindowRelativeMouseMode(window));
    CHECK(camera_x() > 0);
    CHECK((input_get_npad_snapshot().buttons & npad_btn::X) != 0);  // the click still punches

    SDL_Event escape{};
    escape.type = SDL_EVENT_KEY_DOWN;
    escape.key.scancode = SDL_SCANCODE_ESCAPE;
    input_handle_sdl_event(escape, window);
    CHECK(!SDL_GetWindowRelativeMouseMode(window));

    input_shutdown();
    SDL_DestroyWindow(window);
    SDL_Quit();
}

void test_host_audio_muted() {
    b2::platform::audio_config().muted = true;
    b2::platform::HostAudioOut ao;
    CHECK(ao.open(48000, 2));
    CHECK(ao.is_open());
    CHECK(ao.sample_rate() == 48000);
    CHECK(ao.channels() == 2);
    b2::i16 pcm[256]{};
    ao.set_started(true);
    ao.set_volume(0.8f);
    ao.submit_pcm_s16(pcm, sizeof(pcm));
    CHECK(ao.queued_bytes() == 0);
    ao.close();
    CHECK(!ao.is_open());
}

// SDL counts who uses the audio system: closing one output must not shut it down for the other
void test_two_audio_outputs() {
    SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");
    b2::platform::audio_config().muted = false;
    b2::platform::HostAudioOut first, second;
    CHECK(first.open(48000, 2));
    CHECK(second.open(48000, 2));
    first.close();
    CHECK(SDL_WasInit(SDL_INIT_AUDIO) != 0);
    second.close();
    CHECK(SDL_WasInit(SDL_INIT_AUDIO) == 0);
    b2::platform::audio_config().muted = true;
}

}  // namespace

int main() {
    CHECK(GetACP() == CP_UTF8);  // utf8.manifest reaches every program, so paths and arguments may use any language
    test_bayonetta_pc_keyboard_mouse_bindings();
    test_auto_input_script();
    test_click_locks_mouse();
    test_host_audio_muted();
    test_two_audio_outputs();
    if (g_fails == 0) {
        std::printf("[b2_platform_tests] ALL PASSED!\n");
        return 0;
    }
    std::fprintf(stderr, "[b2_platform_tests] %d FAILURES!\n", g_fails);
    return 1;
}
