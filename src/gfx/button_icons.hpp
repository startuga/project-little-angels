#pragma once

#include "common/types.hpp"
#include "platform/host_input.hpp"
#include "runtime/button_signs.hpp"

#include <vector>

namespace b2::gfx {

// The picture that a button gets with a keyboard and a mouse, or with a controller that is not of the Switch, `times` larger than
// `width` and `height`. Four bytes for each pixel: red, green, blue and straight transparency. Everything is drawn here, with
// lines and curves, so no picture has to come with the program. Empty: the one of the game is right.
std::vector<u8> draw_button_icon(platform::ButtonSet set, rt::ButtonSign sign, u32 width, u32 height, u32 times);

}  // namespace b2::gfx
