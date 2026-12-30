#pragma once

#include "common/types.hpp"

namespace b2::rt {

inline constexpr u64 kTicksPerSecond = 19'200'000;  // As on the console

// The only clock that the game has. It does not go on while the game is held.
u64 game_ticks();

// With the menu of this program open, the game stays in the same instant: its clock and its sound, which the game times its videos
// by, stop together. The thread that draws stops too, and it is the one that calls this.
void hold_game_time(bool held);
bool game_time_held();

}  // namespace b2::rt
