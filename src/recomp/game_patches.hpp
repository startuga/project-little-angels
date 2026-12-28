#pragma once

#include "common/types.hpp"

namespace b2::recomp {

// A small change to the code of the game, at one instruction. What it calls is in runtime/game_options.hpp, and with the
// original options of the user, and without a mouse, it changes nothing.
struct GamePatch {
    u64 pc;
    u32 insn;          // What the game has there. Any other program stays as it is.
    bool replaces;     // The code takes the place of the instruction. Otherwise it goes after it.
    const char* code;  // C++, inside the translated function
};

const GamePatch* find_game_patch(u64 pc, u32 insn);
u64 game_patch_count();

}  // namespace b2::recomp
