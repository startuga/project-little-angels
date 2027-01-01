#pragma once

#include "common/types.hpp"

namespace b2::rt {

inline constexpr float kGameFieldOfView = 50.0f;  // Degrees from top to bottom, of most cameras while playing

// What the user can choose that changes the code of the game. After the start only the menu over the game changes it, while the game waits.
struct GameOptions {
    bool scenes_60fps = false;
    float field_of_view = kGameFieldOfView;  // Only while playing
    float wider = 1.0f;  // Than 16:9. The graphics set it when they choose the size of the picture.
    float object_distance = 1.0f, shadow_distance = 1.0f;  // Times the original
    float shadow_resolution = 1.0f;  // Times the original. The graphics set it too.
    bool steady_shadows = false;  // They do not depend on the area where the camera is
    bool other_buttons = false;  // Than those of the Switch, in the texts and the menus. The graphics set it when they can draw them.
    bool follow_buttons = false;  // They can change while the game runs, so it matters where they are
};
extern GameOptions g_game_options;

// For the changes in recomp/game_patches.cpp. All of them do nothing with the original options, except those of the mouse.
bool scene_running_now();  // Drawn by the game, not a recorded movie: those always have 30 pictures per second
inline bool scenes_at_60() { return g_game_options.scenes_60fps && scene_running_now(); }
u32 scene_base_step(u32 original);  // Sixtieths a picture lasts: 2 too when the computer only reaches 30 fps
float scene_step(float original);  // Sixtieths the game moves in this picture. More than 1 when the computer is too slow.
void keep_scene_time();  // Changes the step the game has just measured, so that all of them together last what the sound does

bool menu_waiting();  // A menu is open, over the game or not, and can be used
bool playing_now();   // The player has the character, or would without a menu

// What the mouse moved since the game last read its controller, in degrees. To the right and up are more than 0.
struct MouseTurn {
    float yaw = 0, pitch = 0;
    bool on_stick = false;  // The right stick has it too
};
extern MouseTurn g_mouse_turn;
// The game has just written how much its right stick turns a camera in this step. The mouse turns it exactly what it moved,
// without the limits of a stick. Without a mouse nothing changes.
void turn_with_mouse(u64 camera, bool up_and_down, bool sideways);  // In the directions that the place allows
// The game takes a third of a second to bring a camera to where it has to be. What the mouse turned is already there.
void follow_mouse(u64 camera);

// Angles in radians, from the one the game wants to the one that is shown
float camera_angle(u64 camera, float original);  // For each camera in each picture. The main one goes first.
float seen_angle(float original);  // For what has to agree with the main camera

float picture_shape(float original);  // Width divided by height. Only that of the screen changes, not that of a round light.
void picture_to_interface(u64 point);  // From pixels of the picture to those of the interface, which is in its 16:9 middle
// An effect that moves with the camera, such as the colour of the water, was made for the original picture. It gets the same
// place and size in the picture as before.
void keep_in_picture(u64 effect);

// An object that looks that many times larger, or a limit that many times farther, keeps its detail that many times farther
inline float object_reach(float original) { return original * g_game_options.object_distance; }
inline float small_shadow_reach(float original) { return original * g_game_options.shadow_distance; }
// `shadows` is where the game keeps those of a place. They have two zones, one after the other, each with half of the picture.
float shadow_reach(u64 shadows, int zone);  // Metres from the camera to the end of a zone
// Some places have areas, invisible boxes. The game takes the shadow of the objects of an area when the camera is not in it, and the
// camera also leaves it through the top, when it looks down. `original`: 1 if there is a shadow.
inline u32 shadow_from_outside(u32 original) { return g_game_options.steady_shadows ? 1u : original; }
float sun_place(u64 shadows, float original);  // Far enough to have behind it nothing that makes a shadow
// What the game has just written for its shaders at `values`, one for each zone, as parts of a picture that now covers more
void shadow_edges(u64 shadows, u64 values);  // How wide the soft edge is
void shadow_margins(u64 shadows, u64 values);  // How far behind what makes it a shadow starts

}  // namespace b2::rt
