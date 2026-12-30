#include "platform/host_audio.hpp"
#include "platform/host_input.hpp"
#include "platform/options.hpp"
#include "platform/settings.hpp"

#include <SDL3/SDL.h>
#include <process.h>
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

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
    auto s = map_bayonetta_pc_controls(keys, 0);
    CHECK(s.stick_lx == 0 && s.stick_ly == 32767);
    CHECK((s.buttons & npad_btn::StickLUp) != 0);

    keys[SDL_SCANCODE_D] = true;
    s = map_bayonetta_pc_controls(keys, 0);
    const double diag = std::sqrt(double(s.stick_lx) * s.stick_lx + double(s.stick_ly) * s.stick_ly);
    CHECK(diag > 32700.0 && diag <= 32768.0);

    keys[SDL_SCANCODE_LCTRL] = true;  // Walk modifier scales stick to ~45%
    s = map_bayonetta_pc_controls(keys, 0);
    const double walk_mag = std::sqrt(double(s.stick_lx) * s.stick_lx + double(s.stick_ly) * s.stick_ly);
    CHECK(walk_mag > 14000.0 && walk_mag < 15500.0);

    // 2. Combat bindings from official Bayonetta PC screenshots
    std::memset(keys, 0, sizeof(keys));
    CHECK((map_bayonetta_pc_controls(keys, 1u).buttons & npad_btn::X) != 0);  // LMB = Punch (X)
    CHECK((map_bayonetta_pc_controls(keys, 4u).buttons & npad_btn::A) != 0);  // RMB = Kick (A)
    CHECK((map_bayonetta_pc_controls(keys, 2u).buttons & npad_btn::Y) != 0);  // MMB = Action (Y)

    auto test_key = [&](int sc, b2::u64 expected) {
        std::memset(keys, 0, sizeof(keys));
        keys[sc] = true;
        const auto res = map_bayonetta_pc_controls(keys, 0);
        CHECK((res.buttons & expected) == expected);
    };

    test_key(SDL_SCANCODE_RETURN,    npad_btn::A);                     // Enter = Ok / Confirm
    test_key(SDL_SCANCODE_RSHIFT,    npad_btn::A);                     // R Shift = Kick (A)
    test_key(SDL_SCANCODE_SPACE,     npad_btn::B);                     // Space = Jump (B)
    test_key(SDL_SCANCODE_E,         npad_btn::Y);                     // E = Action (Y)
    test_key(SDL_SCANCODE_R,         npad_btn::X | npad_btn::A);       // R = Chance Attack (X+A)
    test_key(SDL_SCANCODE_F,         npad_btn::StickL);                // F = Gravity Reset (L3)
    test_key(SDL_SCANCODE_Q,         npad_btn::L);                     // Q = Taunt / Umbran Climax (L)
    test_key(SDL_SCANCODE_COMMA,     npad_btn::R);                     // , = Change Weapon (R)
    test_key(SDL_SCANCODE_PERIOD,    npad_btn::R);                     // . = Change Weapon (R)
    test_key(SDL_SCANCODE_LALT,      npad_btn::ZL);                    // Alt = Lock-On (ZL)
    test_key(SDL_SCANCODE_LSHIFT,    npad_btn::ZR);                    // Shift = Evade (ZR)
    test_key(SDL_SCANCODE_INSERT,    npad_btn::StickR);                // Insert = Reset Camera (R3)
    test_key(SDL_SCANCODE_1,         npad_btn::Left);                  // 1 = Use Item (Left)
    test_key(SDL_SCANCODE_2,         npad_btn::Up);                    // 2 = Use Item (Top)
    test_key(SDL_SCANCODE_3,         npad_btn::Right);                 // 3 = Use Item (Right)
    test_key(SDL_SCANCODE_TAB,       npad_btn::Minus);                 // Tab = Game Menu (Minus)
    test_key(SDL_SCANCODE_ESCAPE,    npad_btn::Plus);                  // Esc = Pause Menu (Plus)

    // 3. Camera keyboard keys (Home/End/Delete/PageDown)
    std::memset(keys, 0, sizeof(keys));
    keys[SDL_SCANCODE_HOME] = true;
    CHECK(map_bayonetta_pc_controls(keys, 0).stick_ry == 32767);
    keys[SDL_SCANCODE_HOME] = false;
    keys[SDL_SCANCODE_END] = true;
    CHECK(map_bayonetta_pc_controls(keys, 0).stick_ry == -32767);
    keys[SDL_SCANCODE_END] = false;
    keys[SDL_SCANCODE_DELETE] = true;
    CHECK(map_bayonetta_pc_controls(keys, 0).stick_rx == -32767);
    keys[SDL_SCANCODE_DELETE] = false;
    keys[SDL_SCANCODE_PAGEDOWN] = true;
    CHECK(map_bayonetta_pc_controls(keys, 0).stick_rx == 32767);
    keys[SDL_SCANCODE_PAGEDOWN] = false;


    // 4. In a menu the left button is OK and the right one goes back
    CHECK(map_bayonetta_pc_controls(keys, kMouseChoose).buttons == npad_btn::A);
    CHECK(map_bayonetta_pc_controls(keys, kMouseBack).buttons == npad_btn::B);
    keys[kMenuKeyR] = true;
    CHECK(map_bayonetta_pc_controls(keys, 0).buttons == npad_btn::X);
}

void test_mouse_motion() {
    using namespace b2::platform;
    const auto close_to = [](float a, float b) { return std::fabs(a - b) < 0.001f; };
    const auto moved = [](float x, float y, float speed, bool invert, NpadSnapshot s = {}) {
        add_mouse_motion(s, x, y, speed, invert);
        return s;
    };
    auto s = moved(10, -20, 1, false);
    CHECK(close_to(s.mouse_yaw, 1) && close_to(s.mouse_pitch, 2) && s.mouse_on_stick);
    CHECK(s.stick_rx > 0 && s.stick_ry > s.stick_rx);
    s = moved(10, -20, 2.5f, true);
    CHECK(close_to(s.mouse_yaw, 2.5f) && close_to(s.mouse_pitch, -5) && s.stick_ry == -32767);
    s = moved(1, 0, 0.1f, false);  // The game ignores a stick below a fifth
    CHECK(s.stick_rx > 32767 / 5 && s.stick_rx < 32767 / 4 && s.stick_ry == 0);
    s = moved(-5000, 0, 1, false);
    CHECK(close_to(s.mouse_yaw, -500) && s.stick_rx == -32767);
    CHECK(!moved(0, 0, 1, false).mouse_on_stick);

    // A stick that is in use keeps its movement, and the mouse adds its own
    NpadSnapshot pushed;
    pushed.stick_rx = 20000;
    s = moved(-10, 0, 1, false, pushed);
    CHECK(close_to(s.mouse_yaw, -1) && !s.mouse_on_stick && s.stick_rx == 20000 && s.stick_ry == 0);
}

void test_round_deadzone() {
    using namespace b2::platform;
    const auto pushed = [](float x, float y) {
        apply_round_deadzone(x, y);
        return std::pair(x, y);
    };
    CHECK(pushed(0, 0) == std::pair(0.0f, 0.0f) && pushed(0.05f, -0.05f) == std::pair(0.0f, 0.0f));
    const auto [x, y] = pushed(0.3f, 0.1f);
    CHECK(x > 0.2f && x < 0.3f && std::fabs(x - 3 * y) < 0.001f);  // The same direction
    CHECK(pushed(-1, 0).first == -1.0f && pushed(0, 1).second == 1.0f);
    const auto [dx, dy] = pushed(0.7071f, -0.7071f);
    CHECK(std::hypot(dx, dy) > 0.999f && dy < 0);  // A full diagonal stays full: the character runs from about 0.9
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

b2::platform::NpadSnapshot next_picture(SDL_Window* window) {
    b2::platform::input_end_frame(1, window);
    return b2::platform::input_take_npad_snapshot();
}

SDL_Event key_event(SDL_EventType type, SDL_Scancode key) {
    SDL_Event ev{};
    ev.type = type;
    ev.key.scancode = key;
    return ev;
}

SDL_Event click_event(SDL_EventType type, b2::u8 button) {
    SDL_Event ev{};
    ev.type = type;
    ev.button.button = button;
    return ev;
}

SDL_Event motion_event(float x) {
    SDL_Event ev{};
    ev.type = SDL_EVENT_MOUSE_MOTION;
    ev.motion.xrel = x;
    return ev;
}

// Attacking with a free cursor could hit the window close button and end the game in the middle of a fight.
void test_click_locks_mouse() {
    using namespace b2::platform;
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    CHECK(SDL_Init(SDL_INIT_VIDEO));
    SDL_Window* window = SDL_CreateWindow("test", 64, 64, SDL_WINDOW_HIDDEN);
    CHECK(window != nullptr);
    input_init(window);

    const auto camera_x = [&] {
        input_handle_sdl_event(motion_event(200), window);
        return next_picture(window).mouse_yaw;
    };
    CHECK(!SDL_GetWindowRelativeMouseMode(window));
    CHECK(camera_x() == 0);

    input_handle_sdl_event(click_event(SDL_EVENT_MOUSE_BUTTON_DOWN, SDL_BUTTON_LEFT), window);
    CHECK(SDL_GetWindowRelativeMouseMode(window));
    CHECK(camera_x() > 0);
    CHECK(input_get_npad_snapshot().buttons == 0 || input_get_npad_snapshot().buttons == npad_btn::StickRRight);  // This click does not punch
    input_handle_sdl_event(click_event(SDL_EVENT_MOUSE_BUTTON_UP, SDL_BUTTON_LEFT), window);
    input_handle_sdl_event(click_event(SDL_EVENT_MOUSE_BUTTON_DOWN, SDL_BUTTON_LEFT), window);
    CHECK((next_picture(window).buttons & npad_btn::X) != 0);  // The next one does
    input_handle_sdl_event(click_event(SDL_EVENT_MOUSE_BUTTON_UP, SDL_BUTTON_LEFT), window);

    // Esc is the pause menu, and the mouse has to turn the camera as soon as it closes
    input_handle_sdl_event(key_event(SDL_EVENT_KEY_DOWN, SDL_SCANCODE_ESCAPE), window);
    CHECK(SDL_GetWindowRelativeMouseMode(window));
    CHECK((next_picture(window).buttons & npad_btn::Plus) != 0);
    input_handle_sdl_event(key_event(SDL_EVENT_KEY_UP, SDL_SCANCODE_ESCAPE), window);
    input_handle_sdl_event(key_event(SDL_EVENT_KEY_DOWN, SDL_SCANCODE_F1), window);
    CHECK(!SDL_GetWindowRelativeMouseMode(window));

    // Over the whole monitor it does not wait for a click. A window does, because it may be there to be moved.
    const auto window_event = [&](SDL_EventType type) {
        SDL_Event ev{};
        ev.type = type;
        input_handle_sdl_event(ev, window);
        return SDL_GetWindowRelativeMouseMode(window);
    };
    CHECK(!window_event(SDL_EVENT_WINDOW_FOCUS_GAINED));
    SDL_ShowWindow(window);
    CHECK(SDL_SetWindowFullscreen(window, true));
    CHECK((SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) != 0);
    CHECK(window_event(SDL_EVENT_WINDOW_FOCUS_GAINED));
    CHECK(!window_event(SDL_EVENT_WINDOW_FOCUS_LOST));
    CHECK(window_event(SDL_EVENT_WINDOW_FOCUS_GAINED));

    input_shutdown();
    SDL_DestroyWindow(window);
    SDL_Quit();
}

void test_nothing_is_lost_between_pictures() {
    using namespace b2::platform;
    input_init(nullptr);
    next_picture(nullptr);

    // Pressed and released before the picture ends
    const auto tap = [] {
        input_handle_sdl_event(key_event(SDL_EVENT_KEY_DOWN, SDL_SCANCODE_SPACE), nullptr);
        input_handle_sdl_event(key_event(SDL_EVENT_KEY_UP, SDL_SCANCODE_SPACE), nullptr);
        input_handle_sdl_event(click_event(SDL_EVENT_MOUSE_BUTTON_DOWN, SDL_BUTTON_LEFT), nullptr);
        input_handle_sdl_event(click_event(SDL_EVENT_MOUSE_BUTTON_UP, SDL_BUTTON_LEFT), nullptr);
    };
    tap();
    CHECK(next_picture(nullptr).buttons == (npad_btn::B | npad_btn::X));
    CHECK(next_picture(nullptr).buttons == 0);

    // The game skips a picture: the press waits for it, but not for long
    tap();
    input_end_frame(1, nullptr);
    CHECK(next_picture(nullptr).buttons == (npad_btn::B | npad_btn::X));
    CHECK(next_picture(nullptr).buttons == 0);
    tap();
    for (int i = 0; i < 30; ++i) input_end_frame(1, nullptr);
    CHECK(input_take_npad_snapshot().buttons == 0);

    // Held for as long as it is down
    input_handle_sdl_event(key_event(SDL_EVENT_KEY_DOWN, SDL_SCANCODE_LALT), nullptr);
    for (int i = 0; i < 30; ++i) CHECK(next_picture(nullptr).buttons == npad_btn::ZL);
    input_handle_sdl_event(key_event(SDL_EVENT_KEY_UP, SDL_SCANCODE_LALT), nullptr);
    CHECK(next_picture(nullptr).buttons == 0);
    input_shutdown();
}

void test_mouse_in_menus() {
    using namespace b2::platform;
    input_init(nullptr);
    const auto down = [](b2::u8 button) { input_handle_sdl_event(click_event(SDL_EVENT_MOUSE_BUTTON_DOWN, button), nullptr); };
    const auto up = [](b2::u8 button) { input_handle_sdl_event(click_event(SDL_EVENT_MOUSE_BUTTON_UP, button), nullptr); };
    input_set_menu(true);
    down(SDL_BUTTON_LEFT);
    CHECK(next_picture(nullptr).buttons == npad_btn::A);
    input_set_menu(false);  // "Return to Game" with the button still down must not punch
    CHECK(next_picture(nullptr).buttons == npad_btn::A);
    up(SDL_BUTTON_LEFT);
    CHECK(next_picture(nullptr).buttons == 0);
    down(SDL_BUTTON_LEFT);
    down(SDL_BUTTON_RIGHT);
    CHECK(next_picture(nullptr).buttons == (npad_btn::X | npad_btn::A));  // Punch and kick again
    input_set_menu(true);
    CHECK(next_picture(nullptr).buttons == (npad_btn::X | npad_btn::A));
    up(SDL_BUTTON_LEFT);
    up(SDL_BUTTON_RIGHT);
    down(SDL_BUTTON_RIGHT);
    CHECK(next_picture(nullptr).buttons == npad_btn::B);
    up(SDL_BUTTON_RIGHT);

    SDL_Event r = key_event(SDL_EVENT_KEY_DOWN, SDL_SCANCODE_R);
    input_handle_sdl_event(r, nullptr);
    CHECK(next_picture(nullptr).buttons == npad_btn::X);
    input_set_menu(false);
    r.key.repeat = true;
    input_handle_sdl_event(r, nullptr);
    CHECK(next_picture(nullptr).buttons == npad_btn::X);
    input_handle_sdl_event(key_event(SDL_EVENT_KEY_UP, SDL_SCANCODE_R), nullptr);
    CHECK(next_picture(nullptr).buttons == 0);
    r.key.repeat = false;
    input_handle_sdl_event(r, nullptr);
    CHECK(next_picture(nullptr).buttons == (npad_btn::X | npad_btn::A));
    input_handle_sdl_event(key_event(SDL_EVENT_KEY_UP, SDL_SCANCODE_R), nullptr);
    input_shutdown();
}

// The game may read its controller twice, or not at all, for one picture
void test_mouse_turns_once() {
    using namespace b2::platform;
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    CHECK(SDL_Init(SDL_INIT_VIDEO));
    SDL_Window* window = SDL_CreateWindow("test", 64, 64, SDL_WINDOW_HIDDEN);
    input_init(window);
    input_handle_sdl_event(click_event(SDL_EVENT_MOUSE_BUTTON_DOWN, SDL_BUTTON_LEFT), window);
    input_handle_sdl_event(motion_event(30), window);
    input_end_frame(1, window);
    input_handle_sdl_event(motion_event(20), window);
    CHECK(std::fabs(next_picture(window).mouse_yaw - 5.0f) < 0.001f);
    CHECK(input_take_npad_snapshot().mouse_yaw == 0);
    CHECK(next_picture(window).mouse_yaw == 0);
    input_shutdown();
    SDL_DestroyWindow(window);
    SDL_Quit();
}

// Virtual controllers: every one is ready, and the last one touched plays
void test_several_gamepads() {
    using namespace b2::platform;
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");  // This window never has the focus
    // Without the real ones of this computer
    for (const char* hint : {SDL_HINT_JOYSTICK_HIDAPI, SDL_HINT_XINPUT_ENABLED, SDL_HINT_JOYSTICK_RAWINPUT, SDL_HINT_JOYSTICK_DIRECTINPUT, SDL_HINT_JOYSTICK_WGI, SDL_HINT_JOYSTICK_GAMEINPUT}) {
        SDL_SetHint(hint, "0");
    }
    CHECK(SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD));
    SDL_Window* window = SDL_CreateWindow("test", 64, 64, SDL_WINDOW_HIDDEN);
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    const SDL_JoystickID ids[2] = {SDL_AttachVirtualJoystick(&desc), SDL_AttachVirtualJoystick(&desc)};
    CHECK(ids[0] != 0 && ids[1] != 0);
    input_init(window);
    const auto picture = [&] {
        SDL_Event ev;
        SDL_UpdateGamepads();
        while (SDL_PollEvent(&ev)) input_handle_sdl_event(ev, window);
        return next_picture(window);
    };
    picture();
    SDL_Joystick* pads[2] = {SDL_GetJoystickFromID(ids[0]), SDL_GetJoystickFromID(ids[1])};
    CHECK(pads[0] && pads[1]);
    if (pads[0] && pads[1]) {
        for (SDL_Joystick* pad : {pads[0], pads[1], pads[0]}) {
            SDL_SetJoystickVirtualButton(pad, SDL_GAMEPAD_BUTTON_EAST, true);
            CHECK(picture().buttons == npad_btn::A);
            SDL_SetJoystickVirtualButton(pad, SDL_GAMEPAD_BUTTON_EAST, false);
            CHECK(picture().buttons == 0);
            SDL_SetJoystickVirtualAxis(pad, SDL_GAMEPAD_AXIS_LEFTX, 32767);
            CHECK(picture().stick_lx == 32767);
            SDL_SetJoystickVirtualAxis(pad, SDL_GAMEPAD_AXIS_LEFTX, 0);
            CHECK(picture().stick_lx == 0);
        }
        // A worn stick of the one that is not in use does not disturb
        SDL_SetJoystickVirtualAxis(pads[1], SDL_GAMEPAD_AXIS_LEFTX, 9000);
        CHECK(picture().stick_lx == 0);
        SDL_SetJoystickVirtualButton(pads[0], SDL_GAMEPAD_BUTTON_EAST, true);
        picture();
        SDL_DetachVirtualJoystick(ids[0]);  // Unplugged with a button down
        CHECK((picture().buttons & npad_btn::A) == 0);
        SDL_SetJoystickVirtualButton(pads[1], SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, true);
        CHECK((picture().buttons & npad_btn::L) != 0);

        // The game shows the buttons of what was touched last
        CHECK(input_button_set(ButtonIcons::Auto) == ButtonSet::Xbox && input_button_set(ButtonIcons::Original) == ButtonSet::Switch);
        CHECK(input_button_set(ButtonIcons::PlayStation) == ButtonSet::PlayStation && input_button_set(ButtonIcons::Keyboard) == ButtonSet::Keyboard);
        const auto send = [&](SDL_Event ev) {
            input_handle_sdl_event(ev, window);
            picture();
            return input_button_set(ButtonIcons::Auto);
        };
        CHECK(send(key_event(SDL_EVENT_KEY_DOWN, SDL_SCANCODE_W)) == ButtonSet::Keyboard);
        send(key_event(SDL_EVENT_KEY_UP, SDL_SCANCODE_W));
        SDL_SetJoystickVirtualAxis(pads[1], SDL_GAMEPAD_AXIS_LEFTX, 9000);
        picture();
        CHECK(input_button_set(ButtonIcons::Auto) == ButtonSet::Keyboard);
        SDL_SetJoystickVirtualAxis(pads[1], SDL_GAMEPAD_AXIS_LEFTX, 32767);
        picture();
        CHECK(input_button_set(ButtonIcons::Auto) == ButtonSet::Xbox);
        send(click_event(SDL_EVENT_MOUSE_BUTTON_DOWN, SDL_BUTTON_LEFT));  // The mouse is locked from now on
        send(click_event(SDL_EVENT_MOUSE_BUTTON_UP, SDL_BUTTON_LEFT));
        CHECK(send(motion_event(3)) == ButtonSet::Xbox);  // The table shook
        CHECK(send(motion_event(30)) == ButtonSet::Keyboard);
        input_set_menu(true);
        picture();
        CHECK(input_button_set(ButtonIcons::Auto) == ButtonSet::KeyboardInMenu && input_button_set(ButtonIcons::Xbox) == ButtonSet::Xbox);
        input_set_menu(false);
        picture();
        CHECK(input_button_set(ButtonIcons::Keyboard) == ButtonSet::KeyboardInMenu);  // The menu is still fading
        for (int i = 0; i < 40; ++i) picture();
        CHECK(input_button_set(ButtonIcons::Keyboard) == ButtonSet::Keyboard);
        SDL_SetJoystickVirtualButton(pads[1], SDL_GAMEPAD_BUTTON_EAST, true);
        picture();
        CHECK(input_button_set(ButtonIcons::Auto) == ButtonSet::Xbox);

        // Nothing of what is pressed while the menu of this program is open reaches the game, not even later
        SDL_SetJoystickVirtualButton(pads[1], SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, false);
        SDL_SetJoystickVirtualAxis(pads[1], SDL_GAMEPAD_AXIS_LEFTX, 0);
        CHECK(SDL_GetWindowRelativeMouseMode(window) && picture().buttons == npad_btn::A);
        input_hold(true, window);
        CHECK(!SDL_GetWindowRelativeMouseMode(window) && picture().buttons == 0);
        SDL_SetJoystickVirtualButton(pads[1], SDL_GAMEPAD_BUTTON_EAST, false);
        SDL_SetJoystickVirtualButton(pads[1], SDL_GAMEPAD_BUTTON_SOUTH, true);
        send(key_event(SDL_EVENT_KEY_DOWN, SDL_SCANCODE_W));
        send(click_event(SDL_EVENT_MOUSE_BUTTON_DOWN, SDL_BUTTON_LEFT));
        CHECK(picture().buttons == 0 && picture().stick_ly == 0);
        input_hold(false, window);
        CHECK(SDL_GetWindowRelativeMouseMode(window));
        CHECK(picture().buttons == 0);  // Still down from then
        SDL_SetJoystickVirtualButton(pads[1], SDL_GAMEPAD_BUTTON_SOUTH, false);
        picture();
        SDL_SetJoystickVirtualButton(pads[1], SDL_GAMEPAD_BUTTON_SOUTH, true);
        CHECK(picture().buttons == npad_btn::B);
        SDL_SetJoystickVirtualButton(pads[1], SDL_GAMEPAD_BUTTON_SOUTH, false);
        picture();
        SDL_DetachVirtualJoystick(ids[1]);
        picture();
        CHECK(input_button_set(ButtonIcons::Auto) == ButtonSet::Keyboard);
    }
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

void test_settings_text() {
    using namespace b2::platform;
    std::vector<std::string> problems;
    CHECK(parse_settings(default_settings_text(), problems) == Settings{});  // The file and the program agree on defaults
    CHECK(parse_settings("", problems) == Settings{});
    CHECK(problems.empty());

    Settings s = parse_settings("\xEF\xBB\xBF[game]\r\nmain = C:\\Jogos\\Ação; #1 = (En,Ja)\\main\r\nlanguage=ZH-hant\r\n"
                                "[Video]\n  Mode =  Fullscreen \nresolution = 2560 x 1440\n"
                                "internal_resolution = 3840x2160\nshadow_resolution = 4X\nanisotropic_filtering = 16x\ncutscene_fps = 60\nfield_of_view = 65\naspect_ratio = Screen\n"
                                "shadow_distance = 3x\nshadow_patches = Fixed\nshadow_culling = Off\nambient_occlusion = GTVBAO\nupscaler = DLSS\nupscaler_quality = Ultra_Performance\ndlss_model = K\nobject_distance = Max\ntexture_quality = Enhanced\nhud_quality = Enhanced\nbutton_icons = PlayStation\nframe_rate = Unlimited\n"
                                "monitor = 2\nvsync = no\nhdr = HDR10\nhdr_peak_brightness = 1000\nhdr_picture_brightness = 250\nhdr_hud_brightness = 120\nhdr_gamma = sRGB\nhdr_highlights = Detailed\ntexture_decoding = GPU\n[audio]\n; volume = 5\nvolume = 35\nmute = on\noutput = Stereo\n"
                                "[mouse]\nspeed = 2.5\ninvert_y = TRUE\n[launcher]\nambience = off\nmenu_sounds = off\nborders = off\n"
                                "[log]\nfile = off\nperformance = off\ngame_calls = off", problems);
    CHECK(problems.empty());
    CHECK(s.main_file == "C:\\Jogos\\Ação; #1 = (En,Ja)\\main");
    CHECK(s.language == "zh-Hant");
    CHECK(s.window_mode == WindowMode::Fullscreen && s.monitor == 2 && !s.vsync && s.gpu_texture_decoding);
    CHECK(s.resolution_width == 2560 && s.resolution_height == 1440);
    CHECK(s.internal_height == 2160 && s.shadow_scale == 4 && s.anisotropy == 16 && s.cutscenes_60fps && s.field_of_view == 65);
    CHECK(s.shadow_distance == 3 && s.clean_shadows && s.steady_shadows && s.object_distance == 1000 && s.sharper_textures && s.hud_quality == HudQuality::Enhanced && s.frame_rate == 0);
    CHECK(s.button_icons == ButtonIcons::PlayStation && s.ambient_occlusion == AmbientOcclusion::GtVbao);
    CHECK(s.upscaler == Upscaler::Dlss && s.upscaler_quality == UpscalerQuality::UltraPerformance && s.dlss_model == DlssModel::K);
    CHECK(s.hdr == Hdr::Hdr10 && s.hdr_peak == 1000 && s.hdr_picture == 250 && s.hdr_hud == 120 && s.hdr_srgb_gamma && s.hdr_highlights);
    CHECK(kAspectRatios[s.aspect_ratio].name == "screen" && kAspectRatios[s.aspect_ratio].width == 0);
    CHECK(s.volume == 35 && s.mute && s.mouse_speed == 2.5f && s.invert_mouse_y);
    CHECK(kSoundOutputs[s.sound_output].channels == 2 && kSoundOutputs[Settings{}.sound_output].channels == 6);
    CHECK(!s.launcher_ambience && !s.launcher_menu_sounds && !s.launcher_borders);
    CHECK(!s.log && !s.log_performance && !s.log_game_calls);

    // Nonsense keeps the default and is reported
    s = parse_settings("[video]\nmode = big\nresolution = 0x0\nresolution = 1920\nmonitor = -1\nvsync =\n"
                       "[audio]\nvolume = 101\nvolume = 5O\n[mouse]\nspeed = nan\n[game]\nlanguage = pt\ncheats = on\nmain",
                       problems);
    CHECK(s == Settings{});
    CHECK(problems.size() == 10);

    problems.clear();
    CHECK(parse_settings("[video]\ninternal_resolution = 1280x720", problems) == Settings{});
    CHECK(parse_settings("[video]\ninternal_resolution = 7680x4320", problems).internal_height == 4320);
    CHECK(problems.empty());
    for (const char* size : {"1920x1200", "1440x1080", "1600x900", "5431x3055", "15360x8640", "2x"}) {
        CHECK(parse_settings(std::string("[video]\ninternal_resolution = ") + size, problems) == Settings{});
    }
    CHECK(problems.size() == 6);

    problems.clear();
    CHECK(parse_settings("[video]\nshadow_resolution = Original", problems) == Settings{});
    CHECK(parse_settings("[video]\nshadow_resolution = 8x", problems).shadow_scale == 8);
    CHECK(problems.empty());
    for (const char* times : {"0x", "9x", "2", "x", "", "-2x", "2.5x", "4096"}) {
        CHECK(parse_settings(std::string("[video]\nshadow_resolution = ") + times, problems) == Settings{});
    }
    CHECK(problems.size() == 8);

    problems.clear();
    CHECK(parse_settings("[video]\nanisotropic_filtering = original", problems) == Settings{});
    CHECK(parse_settings("[video]\nanisotropic_filtering = 2x", problems).anisotropy == 2);
    CHECK(problems.empty());
    for (const char* times : {"0x", "3x", "32x", "16", "on"}) {
        CHECK(parse_settings(std::string("[video]\nanisotropic_filtering = ") + times, problems) == Settings{});
    }
    CHECK(problems.size() == 5);

    problems.clear();
    CHECK(parse_settings("[video]\ntexture_quality = Original", problems) == Settings{});
    CHECK(parse_settings("[video]\ntexture_quality = enhanced", problems).sharper_textures && problems.empty());
    for (const char* quality : {"on", "smooth", ""}) CHECK(parse_settings(std::string("[video]\ntexture_quality = ") + quality, problems) == Settings{});
    CHECK(problems.size() == 3);

    problems.clear();
    CHECK(parse_settings("[video]\nhdr = off\nhdr_peak_brightness = Auto\nhdr_picture_brightness = auto\nhdr_hud_brightness = Picture\nhdr_gamma = 2.2\nhdr_highlights = Original", problems) == Settings{});
    CHECK(parse_settings("[video]\nhdr = scRGB", problems).hdr == Hdr::ScRgb && problems.empty());
    for (const char* wrong : {"hdr = on", "hdr =", "hdr_peak_brightness = 79", "hdr_peak_brightness = 10001", "hdr_picture_brightness = picture", "hdr_hud_brightness = auto",
                              "hdr_hud_brightness = 0", "hdr_gamma = 2.4", "hdr_highlights = on"}) {
        CHECK(parse_settings(std::string("[video]\n") + wrong, problems) == Settings{});
    }
    CHECK(problems.size() == 9);

    problems.clear();
    CHECK(parse_settings("[video]\nshadow_culling = Original", problems) == Settings{});
    CHECK(parse_settings("[video]\nshadow_culling = off", problems).steady_shadows && problems.empty());
    for (const char* wrong : {"on", "fixed", ""}) CHECK(parse_settings(std::string("[video]\nshadow_culling = ") + wrong, problems) == Settings{});
    CHECK(parse_settings("[video]\nambient_occlusion = Off", problems) == Settings{});
    CHECK(parse_settings("[video]\nambient_occlusion = XeGTAO", problems).ambient_occlusion == AmbientOcclusion::XeGtao);
    for (const char* wrong : {"on", "original", "ssao", ""}) CHECK(parse_settings(std::string("[video]\nambient_occlusion = ") + wrong, problems) == Settings{});
    CHECK(problems.size() == 7);

    problems.clear();
    CHECK(parse_settings("[video]\nupscaler = Off\nupscaler_quality = Quality\ndlss_model = Auto", problems) == Settings{});
    CHECK(parse_settings("[video]\ndlss_model = j", problems).dlss_model == DlssModel::J && parse_settings("[video]\ndlss_model = M", problems).dlss_model == DlssModel::M);
    CHECK(parse_settings("[video]\nupscaler = fsr\nupscaler_quality = native", problems).upscaler_quality == UpscalerQuality::NativeAa && problems.empty());
    for (const char* wrong : {"upscaler = on", "upscaler = fsr2", "upscaler =", "upscaler_quality = 2x", "upscaler_quality = ultra", "dlss_model = f", "dlss_model = 11"}) {
        CHECK(parse_settings(std::string("[video]\n") + wrong, problems) == Settings{});
    }
    CHECK(problems.size() == 7);

    problems.clear();
    CHECK(parse_settings("[video]\nshadow_patches = Original", problems) == Settings{});
    for (const char* fixed : {"fixed", "removed"}) CHECK(parse_settings(std::string("[video]\nshadow_patches = ") + fixed, problems).clean_shadows);
    CHECK(problems.empty());
    for (const char* wrong : {"on", "2x", ""}) CHECK(parse_settings(std::string("[video]\nshadow_patches = ") + wrong, problems) == Settings{});
    CHECK(problems.size() == 3);

    problems.clear();
    CHECK(parse_settings("[video]\nhud_quality = Original", problems) == Settings{});
    CHECK(parse_settings("[video]\nhud_quality = smooth", problems).hud_quality == HudQuality::Smooth);
    CHECK(problems.empty());
    for (const char* quality : {"on", "2x", ""}) CHECK(parse_settings(std::string("[video]\nhud_quality = ") + quality, problems) == Settings{});
    CHECK(problems.size() == 3);

    problems.clear();
    CHECK(parse_settings("[video]\nbutton_icons = Original", problems) == Settings{});
    CHECK(parse_settings("[video]\nbutton_icons = auto", problems).button_icons == ButtonIcons::Auto);
    CHECK(parse_settings("[video]\nbutton_icons = keyboard", problems).button_icons == ButtonIcons::Keyboard);
    CHECK(parse_settings("[video]\nbutton_icons = xbox", problems).button_icons == ButtonIcons::Xbox);
    CHECK(problems.empty());
    for (const char* icons : {"on", "switch", ""}) CHECK(parse_settings(std::string("[video]\nbutton_icons = ") + icons, problems) == Settings{});
    CHECK(problems.size() == 3);

    problems.clear();
    CHECK(parse_settings("[video]\ntexture_decoding = CPU", problems) == Settings{});
    CHECK(parse_settings("[video]\ntexture_decoding = gpu", problems).gpu_texture_decoding);
    CHECK(problems.empty());
    for (const char* who : {"on", "original", ""}) CHECK(parse_settings(std::string("[video]\ntexture_decoding = ") + who, problems) == Settings{});
    CHECK(problems.size() == 3);

    problems.clear();
    CHECK(parse_settings("[video]\ncutscene_fps = Original", problems) == Settings{});
    CHECK(parse_settings("[video]\ncutscene_fps = 30", problems) == Settings{});
    CHECK(parse_settings("[video]\ncutscene_fps = 60", problems).cutscenes_60fps);
    CHECK(problems.empty());
    for (const char* fps : {"0", "120", "60 fps", "on", ""}) {
        CHECK(parse_settings(std::string("[video]\ncutscene_fps = ") + fps, problems) == Settings{});
    }
    CHECK(problems.size() == 5);

    problems.clear();
    CHECK(parse_settings("[video]\nshadow_distance = Original\nobject_distance = original", problems) == Settings{});
    CHECK(parse_settings("[video]\nobject_distance = 8x", problems).object_distance == 8);
    CHECK(problems.empty());
    for (const char* wrong : {"shadow_distance = 5x", "shadow_distance = max", "shadow_distance = 2", "object_distance = 3x", "object_distance = 0x", "object_distance ="}) {
        CHECK(parse_settings(std::string("[video]\n") + wrong, problems) == Settings{});
    }
    CHECK(problems.size() == 6);
    problems.clear();

    CHECK(parse_settings("[video]\nframe_rate = Original", problems) == Settings{});
    CHECK(parse_settings("[video]\nframe_rate = 60", problems) == Settings{});
    CHECK(parse_settings("[video]\nframe_rate = 144", problems).frame_rate == 144);
    CHECK(problems.empty());
    for (const char* wrong : {"0", "30", "100", "120 fps", "max", ""}) CHECK(parse_settings(std::string("[video]\nframe_rate = ") + wrong, problems) == Settings{});
    CHECK(problems.size() == 6);
    problems.clear();

    CHECK(parse_settings("[video]\nfield_of_view = Original", problems) == Settings{});
    CHECK(parse_settings("[video]\nfield_of_view = 50", problems) == Settings{});
    CHECK(parse_settings("[video]\nfield_of_view = 70", problems).field_of_view == 70);
    CHECK(problems.empty());
    for (const char* degrees : {"0", "62", "90", "55.5", "-55", "wide", ""}) {
        CHECK(parse_settings(std::string("[video]\nfield_of_view = ") + degrees, problems) == Settings{});
    }
    CHECK(problems.size() == 7);

    problems.clear();
    CHECK(parse_settings("[video]\naspect_ratio = Original", problems) == Settings{});
    CHECK(kAspectRatios[parse_settings("[video]\naspect_ratio = 21:9", problems).aspect_ratio].height == 27);
    CHECK(problems.empty());
    for (const char* shape : {"16:10", "21/9", "auto", ""}) {
        CHECK(parse_settings(std::string("[video]\naspect_ratio = ") + shape, problems) == Settings{});
    }
    CHECK(problems.size() == 4);
}

void test_changing_one_setting() {
    using b2::platform::with_setting;
    const std::string text = "; mine\n[game]\nmain =\n\n[video]\nmode = window\n";
    CHECK(with_setting(text, "game", "main", "a b\\main") == "; mine\n[game]\nmain = a b\\main\n\n[video]\nmode = window\n");
    CHECK(with_setting(text, "game", "save", "x") == "; mine\n[game]\nmain =\nsave = x\n\n[video]\nmode = window\n");
    CHECK(with_setting(text, "video", "main", "x") == "; mine\n[game]\nmain =\n\n[video]\nmode = window\nmain = x\n");
    CHECK(with_setting("[a]\nk = 1", "a", "k", "2") == "[a]\nk = 2");
    CHECK(with_setting("[a]", "a", "k", "2") == "[a]\nk = 2");
    CHECK(with_setting("", "audio", "mute", "on") == "\n[audio]\nmute = on\n");
}

void test_settings_file() {
    using namespace b2::platform;
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / ("b2_settings_test ação " + std::to_string(_getpid()));
    fs::remove_all(dir);
    fs::create_directories(dir);
    const fs::path file = dir / "b2recomp.ini";
    const auto read = [&] {
        std::ifstream in(file, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    };
    {
        SettingsFile s(file);
        CHECK(!fs::exists(file));  // Nothing is written before save()
        s.set("game", "main", "jogo\\main");
        CHECK(s.resolve(s.values().main_file) == dir / "jogo" / "main");
        CHECK(s.resolve("D:\\x\\main") == fs::path("D:\\x\\main"));
        CHECK(s.resolve("").empty());
        s.save();
    }
    const std::string written = read();
    CHECK(written.find("main = jogo\\main\r\n") != std::string::npos);
    CHECK(!fs::exists(dir / "b2recomp.ini.tmp"));
    {
        SettingsFile s(file);
        CHECK(s.values().main_file == "jogo\\main");
        s.save();
        CHECK(read() == written);  // Untouched when nothing changed
        s.set("audio", "volume", "50");
        s.save();
    }
    CHECK(SettingsFile(file).values().volume == 50);
    CHECK(read().find("\r\r") == std::string::npos);

    // Files of older versions have two sizes. The one of the mode stays, and nothing else changes.
    const auto adopted = [&](const std::string& mode, const std::string& window, const std::string& screen) {
        std::ofstream(file, std::ios::binary) << "[video]\r\n; mine\r\nmode = " << mode << "\r\nwindow_size = " << window
                                              << "\r\n; Resolution of the monitor in fullscreen mode: auto keeps the one it has, or for example 1920x1080\r\n"
                                              << "fullscreen_size = " << screen << "\r\n; 1 is the main monitor\r\nmonitor = 2\r\n[audio]\r\nvolume = 20";
        SettingsFile s(file);
        s.save();
        const std::string now = read();
        CHECK(now.starts_with("[video]\r\n; mine\r\nmode = " + mode + "\r\n; What it is for depends on mode."));
        CHECK(now.ends_with("\r\n; 1 is the main monitor\r\nmonitor = 2\r\n[audio]\r\nvolume = 20"));
        CHECK(now.find("_size") == std::string::npos && now.find("; Resolution of") == std::string::npos);
        SettingsFile again(file);
        CHECK(again.values() == s.values());
        again.save();
        CHECK(read() == now);
        return std::to_string(s.values().resolution_width) + "x" + std::to_string(s.values().resolution_height);
    };
    CHECK(adopted("borderless", "1920x1080", "1366x768") == "1920x1080");
    CHECK(adopted("window", "1600x900", "auto") == "1600x900");
    CHECK(adopted("fullscreen", "1600x900", "2560x1440") == "2560x1440");
    CHECK(adopted("fullscreen", "1600x900", "auto") == "0x0");
    CHECK(adopted("window", "1280x720", "2560x1440") == "0x0");  // It was not chosen: every file had it

    // The mouse had a sensitivity with other steps, which is not the speed of now
    std::ofstream(file, std::ios::binary) << "[video]\r\nresolution = auto\r\n[mouse]\r\n; 0.1 to 20\r\nsensitivity = 10\r\ninvert_y = on\r\n; mine\r\n";
    {
        SettingsFile s(file);
        CHECK(s.values().mouse_speed == 1.0f && s.values().invert_mouse_y);
        s.save();
    }
    const std::string now = read();
    CHECK(now.starts_with("[video]\r\nresolution = auto\r\n[mouse]\r\n; How fast the mouse") && now.ends_with("\r\nspeed = 1.0\r\ninvert_y = on\r\n; mine\r\n"));
    CHECK(now.find("sensitivity") == std::string::npos && now.find("; 0.1 to 20\r\n") == std::string::npos);
    std::ofstream(file, std::ios::binary) << "[mouse]\r\nspeed = 2.5\r\nsensitivity = 10";
    CHECK(SettingsFile(file).values().mouse_speed == 2.5f);
    fs::remove_all(dir);
}

}  // namespace

// Whatever is chosen in a menu has to come out the same after writing and reading the settings file
void test_options() {
    using namespace b2::platform;
    const std::vector<ScreenSize> modes = {{640, 480}, {1920, 1080}, {1280, 1024}, {1920, 1080}, {3840, 2160}, {1366, 768}};
    const auto list = [&](const Settings& s) { return list_options(s, 2, {2560, 1440}, modes); };
    const std::vector<Option> options = list(Settings{});
    CHECK(options.size() == 41);
    for (std::size_t i = 0; i < options.size(); ++i) {
        CHECK(options[i].choices.size() >= 2);
        for (std::size_t c = 0; c < options[i].choices.size(); ++c) {
            std::vector<std::string> problems;
            const std::string text = with_setting(default_settings_text(), options[i].section, options[i].key, options[i].choices[c].value);
            const Settings s = parse_settings(text, problems);
            CHECK(problems.empty());
            const Option after = list(s)[i];
            CHECK(after.choices[after.current].value == options[i].choices[c].value);
            CHECK(after.choices.size() == options[i].choices.size());
        }
    }
    const auto find = [](const std::vector<Option>& all, std::string_view key) { return *std::ranges::find(all, key, &Option::key); };
    const auto value = [](const Option& o) { return o.choices[o.current].value; };
    const auto option = [&](std::string_view key) { return find(options, key); };
    const auto offers = [&](std::string_view key, std::size_t count, std::string_view current, std::string_view last) {
        const Option o = option(key);
        return o.choices.size() == count && value(o) == current && o.choices.back().value == last;
    };

    // The pages of the menus: in order, each in one piece, and short enough to be read
    CHECK(std::ranges::is_sorted(options, {}, &Option::category));
    for (std::size_t c = 0; c < std::size(kCategoryNames); ++c) {
        const auto count = std::ranges::count(options, static_cast<Category>(c), &Option::category);
        CHECK(count >= 2 && count <= 8);
    }
    for (const Option& o : options) {
        CHECK((o.category == Category::Launcher) == (o.section == "launcher" || o.section == "log"));
        CHECK((o.category == Category::Hdr) == o.key.starts_with("hdr"));
        if (o.key.starts_with("upscaler_") || o.key.starts_with("dlss_")) CHECK(o.category == option("upscaler").category);
    }

    // What the game has on the console
    for (const std::string_view key : {"aspect_ratio", "internal_resolution", "shadow_resolution", "shadow_distance", "shadow_patches", "shadow_culling", "object_distance",
                                       "anisotropic_filtering", "texture_quality", "hud_quality", "button_icons", "frame_rate", "cutscene_fps", "field_of_view"}) {
        CHECK(option(key).current == 0 && option(key).choices[0].value == "original");
    }
    CHECK(offers("aspect_ratio", 4, "original", "screen") && option("aspect_ratio").choices[1].value == "21:9");
    CHECK(offers("internal_resolution", 8, "original", "7680x4320"));
    CHECK(offers("upscaler", 4, "off", "xess") && option("upscaler").current == 0);
    CHECK(offers("upscaler_quality", 5, "quality", "ultra_performance"));
    CHECK(offers("dlss_model", 5, "auto", "m") && option("dlss_model").current == 0);
    CHECK(option("shadow_resolution").choices[0].label == "Original (1024)" && option("shadow_resolution").choices.back().label == "8x (8192)");
    CHECK(offers("shadow_distance", 4, "original", "4x"));
    CHECK(offers("shadow_patches", 2, "original", "fixed"));
    CHECK(offers("shadow_culling", 2, "original", "off"));
    CHECK(offers("ambient_occlusion", 3, "off", "gtvbao"));
    CHECK(offers("object_distance", 5, "original", "max") && option("object_distance").choices[1].value == "2x");
    CHECK(offers("anisotropic_filtering", 5, "original", "16x"));
    CHECK(offers("texture_quality", 2, "original", "enhanced"));
    CHECK(offers("hud_quality", 3, "original", "enhanced"));
    CHECK(offers("button_icons", 5, "original", "xbox") && option("button_icons").choices[1].value == "auto");
    CHECK(offers("frame_rate", 8, "original", "unlimited") && option("frame_rate").choices[2].value == "120");
    CHECK(offers("cutscene_fps", 2, "original", "60"));
    CHECK(offers("field_of_view", 5, "original", "70") && option("field_of_view").choices[0].label == "Original (50°)");
    CHECK(offers("hdr", 3, "off", "scrgb") && option("hdr").choices[1].value == "hdr10");
    for (const Option& o : options) CHECK(!o.key.starts_with("hdr_") || o.current == 0);
    CHECK(option("hdr_hud_brightness").choices[0].label == "Same as the Picture" && option("hdr_gamma").choices[0].value == "2.2");
    CHECK(offers("texture_decoding", 2, "cpu", "gpu"));
    CHECK(option("output").current == 0 && option("output").choices.size() == 7 && option("output").choices[0].label == "Original (5.1)");

    // Values written by hand stay selected
    Settings odd;
    odd.resolution_width = 1500;
    odd.resolution_height = 850;
    odd.monitor = 3;
    odd.volume = 37;
    odd.mouse_speed = 1.1f;
    odd.hdr_peak = 1337;
    odd.hdr_picture = 80;
    const std::vector<Option> custom = list(odd);
    const auto value_at = [&](std::string_view key, int away) { const Option o = find(custom, key); return o.choices[o.current + static_cast<std::size_t>(away)].value; };
    CHECK(value_at("resolution", 0) == "1500x850" && value_at("monitor", 0) == "3");
    CHECK(value_at("volume", 0) == "37" && value_at("volume", -1) == "35");
    CHECK(value_at("hdr_peak_brightness", 0) == "1337" && value_at("hdr_peak_brightness", 1) == "1400");
    CHECK(find(custom, "hdr_picture_brightness").current == 1 && value_at("hdr_picture_brightness", 1) == "100");
    CHECK(value_at("speed", 0) == "1.1");

    // Without a log there is nothing to choose for its parts, but what was chosen is not forgotten
    Settings no_log;
    no_log.log = no_log.log_performance = false;
    const std::vector<Option> parts = list(no_log);
    CHECK(find(parts, "file").choices.size() == 2 && value(find(parts, "file")) == "off");
    for (const auto& [key, kept] : {std::pair("performance", "off"), std::pair("game_calls", "on")}) {
        CHECK(find(parts, key).choices.size() == 1 && value(find(parts, key)) == kept && find(parts, key).choices[0].label == "Off");
    }
}

// One resolution: of the window, or of the monitor in fullscreen mode
void test_resolution_option() {
    using namespace b2::platform;
    const auto list = [](WindowMode mode, ScreenSize wanted, ScreenSize desktop, const std::vector<ScreenSize>& modes) {
        Settings s;
        s.window_mode = mode;
        s.resolution_width = wanted.width;
        s.resolution_height = wanted.height;
        return list_options(s, 1, desktop, modes)[1];
    };
    const auto chosen = [](const Option& o) { return o.choices[o.current].value + " " + o.choices[o.current].label; };
    const std::vector<ScreenSize> modes = {{640, 480}, {1920, 1080}, {1280, 1024}, {1920, 1080}, {2560, 1440}, {1366, 768}, {1920, 1200}};
    const ScreenSize desktop{2560, 1440};
    using enum WindowMode;

    // The window fits in the monitor, and the monitor only offers what it can show in the shape of the game
    Option o = list(Window, {}, desktop, modes);
    CHECK(o.key == "resolution" && chosen(o) == "auto Automatic (1280 x 720)" && o.choices.back().value == "2560x1440");
    o = list(Fullscreen, {}, desktop, modes);
    CHECK(chosen(o) == "auto Automatic (2560 x 1440)" && o.choices.size() == 4 && o.choices[1].value == "1366x768");

    // The same one goes from mode to mode while the mode can use it. Otherwise it counts as automatic, but is not forgotten.
    for (const WindowMode mode : {Window, Fullscreen}) CHECK(chosen(list(mode, {1920, 1080}, desktop, modes)) == "1920x1080 1920 x 1080");
    CHECK(chosen(list(Window, {1600, 900}, desktop, modes)) == "1600x900 1600 x 900");
    CHECK(chosen(list(Fullscreen, {1600, 900}, desktop, modes)) == "auto Automatic (2560 x 1440)");
    CHECK(chosen(list(Window, {3840, 2160}, desktop, modes)) == "auto Automatic (1280 x 720)");
    CHECK(chosen(list(Fullscreen, {1920, 1200}, desktop, modes)) == "1920x1200 1920 x 1200");  // Written by hand
    for (const ScreenSize wanted : {ScreenSize{}, {1920, 1080}, {7680, 4320}}) {
        o = list(Borderless, wanted, desktop, modes);
        CHECK(o.choices.size() == 1 && o.choices[0].label == "2560 x 1440");
        CHECK(o.choices[0].value == (wanted.width == 0 ? "auto" : std::to_string(wanted.width) + "x" + std::to_string(wanted.height)));
    }

    // The driver can offer sizes above the one of the monitor (DSR), some of them not exactly 16:9
    o = list(Fullscreen, {7680, 4320}, {3840, 2160}, {{3840, 2160}, {4096, 2160}, {5431, 3055}, {7680, 4320}});
    CHECK(o.choices.size() == 4 && o.choices[2].value == "5431x3055" && chosen(o) == "7680x4320 7680 x 4320");

    const std::vector<ScreenSize> ultrawide = {{1920, 1080}, {2560, 1080}, {2560, 1600}, {3440, 1440}};
    CHECK(list(Window, {}, {3440, 1440}, ultrawide).choices.back().value == "3440x1440");
    o = list(Fullscreen, {}, {3440, 1440}, ultrawide);
    CHECK(o.choices.size() == 4 && o.choices[2].value == "2560x1080" && o.choices[3].value == "3440x1440");
}

int main() {
    CHECK(GetACP() == CP_UTF8);  // utf8.manifest reaches every program, so paths and arguments may use any language
    test_bayonetta_pc_keyboard_mouse_bindings();
    test_auto_input_script();
    test_mouse_motion();
    test_round_deadzone();
    test_click_locks_mouse();
    test_nothing_is_lost_between_pictures();
    test_mouse_in_menus();
    test_mouse_turns_once();
    test_several_gamepads();
    test_host_audio_muted();
    test_two_audio_outputs();
    test_settings_text();
    test_changing_one_setting();
    test_settings_file();
    test_options();
    test_resolution_option();
    if (g_fails == 0) {
        std::printf("[b2_platform_tests] ALL PASSED!\n");
        return 0;
    }
    std::fprintf(stderr, "[b2_platform_tests] %d FAILURES!\n", g_fails);
    return 1;
}
