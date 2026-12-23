#pragma once

#include "common/types.hpp"

namespace b2::rt {

// What the user can choose that changes the code of the game. Set before the game starts.
struct GameOptions {
    bool scenes_60fps = false;
};
extern GameOptions g_game_options;

// For the changes in recomp/game_patches.cpp. All of them do nothing with the original options.
bool scene_running_now();  // Drawn by the game, not a recorded movie: those always have 30 pictures per second
inline bool scenes_at_60() { return g_game_options.scenes_60fps && scene_running_now(); }
u32 scene_base_step(u32 original);  // Sixtieths a picture lasts: 2 too when the computer only reaches 30 fps
float scene_step(float original);  // Sixtieths the game moves in this picture. More than 1 when the computer is too slow.

}  // namespace b2::rt
