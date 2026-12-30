#pragma once

#include "common/types.hpp"

#include <array>
#include <optional>

namespace b2::rt {

// The game shows the buttons of its controller in texts and menus. All of them are cuts of one picture, which also has other signs
// (a fist, a boot...). Where each cut is depends on the language, and the game keeps a list of them.
enum class ButtonSign : u32 {
    B, A, Y, X, R, ZR, L, ZL,
    Cross, CrossUpDown, CrossLeftRight, CrossUp, CrossDown, CrossLeft, CrossRight,  // With the arms to press lit
    RightStick, PressRightStick, LeftStick, PressLeftStick, Plus, Minus, TurnRightStick, TurnLeftStick, LeftStickUpDown, LeftStickLeftRight,
    // The next ones go where the game has nothing in the picture.
    // In a menu the mouse chooses and goes back, and in a fight it does other things. A menu can also explain the fight, with these.
    FightB, FightA, FightX,
    LeftStickUp, LeftStickDown,  // The game has them in a picture of their own
    Count
};
inline constexpr u32 kButtonSigns = static_cast<u32>(ButtonSign::Count);

struct SignPlace {
    u32 x = 0, y = 0, w = 0, h = 0;  // In pixels of the picture
    bool operator==(const SignPlace&) const = default;
};
using SignPlaces = std::array<SignPlace, kButtonSigns>;
inline constexpr u32 kButtonPictureSize = 256;  // On each side
// From the list of the game, or nothing if one is missing or the new ones do not fit
std::optional<SignPlaces> places_of_signs(u64 list);

struct ButtonPicture {
    u64 texture = 0;  // The NVNtexture, or 0 while the game has not used it
    SignPlaces places{};
};
ButtonPicture button_picture();
void forget_button_picture(u64 texture);  // The game has no longer that texture
// The graphics say when the picture has the new signs. The game keeps its own until then.
void set_new_signs_drawn(bool drawn);
// The game looks for the buttons of a screen once, when it makes it, and for those of a text each time that it draws it. So when the new
// signs come or go, the screens that are already there have to look again, in the thread of the game.
bool signs_are_old();
void find_signs_again();

// For the changes in recomp/game_patches.cpp. All of them do nothing unless the user chose other pictures for the buttons.
void place_of_character(u64 character, u64 text, u64 line, u64 letter);  // The next one of a text. `letter` is where the text has it.
void sign_of_text(u64 character, u64 cuts, u32 code);  // It is a sign, and the game knows what to draw
void layout_starts();  // The game makes the pieces of a screen, one after another. One of them can be a layout with its own pieces.
void layout_ends();
void cut_of_piece(u64& picture, u64& cut);  // The game is about to look for them, for a piece of a screen
void piece_has_cut(u64 piece);  // It has just found them

}  // namespace b2::rt
