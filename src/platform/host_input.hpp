#pragma once

#include "common/types.hpp"
#include "platform/settings.hpp"

#include <array>
#include <string>

struct SDL_Window;
union SDL_Event;

namespace b2::platform {

// Nintendo Switch nn::hid::NpadButton bitflags (nnSdk 3.6.0)
namespace npad_btn {
constexpr u64 A           = 1ULL << 0;   // Kick / Menu OK
constexpr u64 B           = 1ULL << 1;   // Jump / Menu Cancel
constexpr u64 X           = 1ULL << 2;   // Punch
constexpr u64 Y           = 1ULL << 3;   // Shoot / Action
constexpr u64 StickL      = 1ULL << 4;   // Gravity Reset (L3)
constexpr u64 StickR      = 1ULL << 5;   // Reset Camera / First-Person (R3)
constexpr u64 L           = 1ULL << 6;   // Taunt / Umbran Climax
constexpr u64 R           = 1ULL << 7;   // Change Weapon Set
constexpr u64 ZL          = 1ULL << 8;   // Lock-On
constexpr u64 ZR          = 1ULL << 9;   // Evade / Dodge
constexpr u64 Plus        = 1ULL << 10;  // Pause Menu
constexpr u64 Minus       = 1ULL << 11;  // Game Menu
constexpr u64 Left        = 1ULL << 12;  // D-Pad Left (Item Left)
constexpr u64 Up          = 1ULL << 13;  // D-Pad Up (Item Top)
constexpr u64 Right       = 1ULL << 14;  // D-Pad Right (Item Right)
constexpr u64 Down        = 1ULL << 15;  // D-Pad Down (Item Bottom)
constexpr u64 StickLLeft  = 1ULL << 16;
constexpr u64 StickLUp    = 1ULL << 17;
constexpr u64 StickLRight = 1ULL << 18;
constexpr u64 StickLDown  = 1ULL << 19;
constexpr u64 StickRLeft  = 1ULL << 20;
constexpr u64 StickRUp    = 1ULL << 21;
constexpr u64 StickRRight = 1ULL << 22;
constexpr u64 StickRDown  = 1ULL << 23;
}  // namespace npad_btn

struct NpadSnapshot {
    i64 sampling_number = 0;
    u64 buttons = 0;
    i32 stick_lx = 0;  // -32767..+32767 (Right = +)
    i32 stick_ly = 0;  // -32767..+32767 (Up = +)
    i32 stick_rx = 0;  // -32767..+32767 (Right = +)
    i32 stick_ry = 0;  // -32767..+32767 (Up = +)
    u32 attributes = 1;  // bit 0 = IsConnected
    // What the mouse moved, in degrees (Right = +, Up = +), for the cameras that can turn exactly that much. The right stick
    // follows the mouse too, unless something else moves it, for what the game only does with a stick.
    float mouse_yaw = 0, mouse_pitch = 0;
    bool mouse_on_stick = false;
};

// Which buttons the game should show. With a keyboard and a mouse some do one thing in a menu and another in a fight.
enum class ButtonSet : u32 { Switch, Keyboard, KeyboardInMenu, PlayStation, Xbox };
inline constexpr u32 kButtonSets = 5;

struct InputConfig {
    float mouse_speed = 1.0f;  // Tenths of a degree the camera turns for each step of the mouse
    bool invert_mouse_y = false;
    // Optional scripted inputs for automated/headless testing:
    // Format: "frame:BUTTON:duration,frame2:BUTTON2:duration2"
    // e.g. "260:A:10,330:DOWN:6,350:A:10"
    std::string auto_input_script;
};

InputConfig& input_config();

// Initialize/shutdown SDL3 gamepad subsystem & parse auto-input script
void input_init(SDL_Window* window);
void input_shutdown();

// Called on SDL event thread (VkContext::poll_events)
void input_handle_sdl_event(const SDL_Event& ev, SDL_Window* window);

// While the menu of this program is open, the game gets nothing of what is pressed and the mouse is free. What is still down when it
// closes only counts once it is pressed again.
void input_hold(bool held, SDL_Window* window);

// Called once per rendered frame (from both windowed & headless present)
void input_end_frame(u64 frame_number, SDL_Window* window);

// Thread-safe snapshot queries used by nn::hid HLE
NpadSnapshot input_get_npad_snapshot();
// The same, for when the game reads its controller. Until it does, no press nor movement of the mouse is forgotten.
NpadSnapshot input_take_npad_snapshot();
// While a menu waits for a choice, the left button of the mouse is OK, the right one goes back and R is X alone
void input_set_menu(bool open);
ButtonSet input_button_set(ButtonIcons chosen);  // Those of what the player touched last, unless one kind is chosen
void input_get_keyboard_bitmap(u64 out_bits[4]);
void input_set_rumble(float low_amp, float high_amp);

// Clean-room unit-testable mapping helpers (pure functions, no SDL dependency needed!)
constexpr u32 kMouseLeft = 1, kMouseMiddle = 2, kMouseRight = 4, kMouseChoose = 8, kMouseBack = 16;  // The last two: in a menu
constexpr int kMenuKeyR = 511;  // R pressed in a menu. No key has this number.
NpadSnapshot map_bayonetta_pc_controls(const bool keys[512], u32 mouse_buttons);
void add_mouse_motion(NpadSnapshot& s, float mouse_dx, float mouse_dy, float mouse_speed, bool invert_mouse_y);
void apply_round_deadzone(float& x, float& y);  // -1..+1

// Parse scripted auto-input string ("frame:BTN:dur,...") and evaluate at a given frame
u64 eval_auto_input_script(const std::string& script, u64 frame_number,
                           i32& out_lx, i32& out_ly, i32& out_rx, i32& out_ry);

}  // namespace b2::platform
