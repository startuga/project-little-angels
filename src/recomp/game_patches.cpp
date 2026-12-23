#include "recomp/game_patches.hpp"

#include <algorithm>
#include <iterator>

namespace b2::recomp {

namespace {

// Version 1.2.0 of the game, in the order of their addresses.
//
// Scenes at 60 fps. The game draws its scenes at 30 fps and everything else at 60, and tells them apart by the flag for
// "a scene is running". Many functions test that flag for other reasons, so it stays, and only those that take it as a
// pace are changed. The scene library itself knows both paces.
//
// Field of view. What chooses the detail of the objects and the size of the effects keeps the original angle.
constexpr GamePatch kPatches[] = {
    // How many sixtieths a picture lasts. A shot ends that long before its length is over.
    {0x7b47d0, 0x11000500, false, "ctx.x[0] = scene_base_step(u32(ctx.x[0]));"},
    // The main loop: how long to show each picture and how far to move the game
    {0x99146c, 0xb7280168, true, "if (((ctx.x[8] >> 37) & 1ULL) != 0 && !scenes_at_60()) goto L_991498;"},
    // What is done only in the first picture of a shot
    {0xb54f24, 0x1e201001, false, "ctx.v[1].set_scalar_zero<float>(scene_step(ctx.v[1].f32_at(0)));"},
    // Slow motion until a button is pressed: it counts two sixtieths a picture, except in a kind of scene that is at 60
    {0xb55970, 0x7100091f, false, "if (scene_base_step(2) == 1) fz = true;"},
    {0xb55ae4, 0x7100091f, false, "if (scene_base_step(2) == 1) fz = true;"},
    {0xb55b58, 0x7100091f, false, "if (scene_base_step(2) == 1) fz = true;"},
    // The cone that tells what is in sight, also that of the shadows of the sun
    {0xdb61f8, 0x1e2c1001, false, "ctx.v[0].set_scalar_zero<float>(seen_angle(ctx.v[0].f32_at(0)));"},
    // The angle of every camera, just before its projection is made
    {0xdb6310, 0x4ea41c85, false, "ctx.v[0].set_scalar_zero<float>(camera_angle(ctx.x[19], ctx.v[0].f32_at(0)));"},
    // How large a light should look, to know how much of it is hidden
    {0xe47ef0, 0xbd405a60, false, "ctx.v[0].set_scalar_zero<float>(seen_angle(ctx.v[0].f32_at(0)));"},
    // Blur in the distance: the first picture of a shot must not be mixed with the one before it
    {0xeb1118, 0x1e201000, false, "ctx.v[0].set_scalar_zero<float>(scene_step(ctx.v[0].f32_at(0)));"},
};
static_assert(std::ranges::is_sorted(kPatches, {}, &GamePatch::pc));

}  // namespace

const GamePatch* find_game_patch(u64 pc, u32 insn) {
    const GamePatch* patch = std::ranges::lower_bound(kPatches, pc, {}, &GamePatch::pc);
    return patch != std::end(kPatches) && patch->pc == pc && patch->insn == insn ? patch : nullptr;
}

u64 game_patch_count() { return std::size(kPatches); }

}  // namespace b2::recomp
