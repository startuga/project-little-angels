#pragma once

#include "common/types.hpp"

namespace b2::rt {

inline constexpr float kGameFieldOfView = 50.0f;  // Degrees from top to bottom, of most cameras while playing

// What the user can choose that changes the code of the game. Set before the game starts.
struct GameOptions {
    bool scenes_60fps = false;
    float field_of_view = kGameFieldOfView;  // Only while playing
    float wider = 1.0f;  // Than 16:9. The graphics set it when they choose the size of the picture.
};
extern GameOptions g_game_options;

// For the changes in recomp/game_patches.cpp. All of them do nothing with the original options.
bool scene_running_now();  // Drawn by the game, not a recorded movie: those always have 30 pictures per second
inline bool scenes_at_60() { return g_game_options.scenes_60fps && scene_running_now(); }
u32 scene_base_step(u32 original);  // Sixtieths a picture lasts: 2 too when the computer only reaches 30 fps
float scene_step(float original);  // Sixtieths the game moves in this picture. More than 1 when the computer is too slow.

// Angles in radians, from the one the game wants to the one that is shown
float camera_angle(u64 camera, float original);  // For each camera in each picture. The main one goes first.
float seen_angle(float original);  // For what has to agree with the main camera

float picture_shape(float original);  // Width divided by height. Only that of the screen changes, not that of a round light.
void picture_to_interface(u64 point);  // From pixels of the picture to those of the interface, which is in its 16:9 middle

}  // namespace b2::rt
