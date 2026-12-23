#include "runtime/game_options.hpp"

#include "runtime/memory.hpp"

namespace b2::rt {

GameOptions g_game_options;

namespace {

// Where the game 1.2.0 keeps the addresses of these variables
constexpr u64 kFlags = 0x18668e0;  // u64. Bit 37: a scene or a movie is running
constexpr u64 kMovie = 0x18694b0;  // u32. Not 0: it is a movie
constexpr u64 kClock = 0x1867708;  // The step of the game is a float at 0xc8

u64 variable(u64 pointer) { return mem_read<u64>(g_image_base + pointer); }

}  // namespace

bool scene_running_now() {
    return ((mem_read<u64>(variable(kFlags)) >> 37) & 1) != 0 && mem_read<u32>(variable(kMovie)) == 0;
}

float scene_step(float original) { return scenes_at_60() ? mem_read<float>(variable(kClock) + 0xc8) : original; }

u32 scene_base_step(u32 original) {
    if (!scenes_at_60()) return original;
    return scene_step(1.0f) > 1.5f ? 2 : 1;
}

}  // namespace b2::rt
