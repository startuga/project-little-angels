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
// Field of view. What chooses the detail of the objects and limits the size of the effects keeps the original angle.
//
// Wider pictures. The game keeps working with 1280x720 pixels, which the graphics make wider.
//
// Distance of the objects and of the shadows. Each object has its own limits, and each place those of its shadows.
//
// Mouse. A stick has a speed and a mouse has a movement, which is lost when it goes through a stick.
//
// Buttons. The graphics draw other ones in the picture that has all of them. Some have to change their place there.
//
// Cheats. What the game does for a moment after the character is hit, when other attacks go through her, some of them make last.
constexpr GamePatch kPatches[] = {
    // An attack that reaches a character goes through her. This is after what she can do against it, so that Witch Time still starts.
    {0x1cd20, 0x34000500, true, "if (u32(ctx.x[0]) == 0) { if (!is_invincible(ctx.x[19])) goto L_1cdc0; ctx.x[21] = 0; goto L_1cd70; }"},
    // How long nothing takes health away: for what hurts little by little, and for all the rest
    {0x1f5c4, 0xbc6b6a60, false, "ctx.v[0].set_scalar_zero<float>(unhurt_time(ctx.x[19], ctx.v[0].f32_at(0)));"},
    {0x21548, 0xbc696a60, false, "ctx.v[0].set_scalar_zero<float>(unhurt_time(ctx.x[19], ctx.v[0].f32_at(0)));"},
    // How many halos there are in one that is picked up, and in all those of a moment of a fight
    {0x2a3830, 0xb94b7662, false, "ctx.x[2] = halos_found(u32(ctx.x[2]));"},
    // How many sixtieths a picture lasts. A shot ends that long before its length is over.
    {0x7b47d0, 0x11000500, false, "ctx.x[0] = scene_base_step(u32(ctx.x[0]));"},
    // A mark of the interface that follows something of the world, after asking where it is on the screen
    {0x7d6e88, 0x94051a18, false, "picture_to_interface(ctx.x[19]);"},
    // An effect that bends what is behind it, such as water on the lens, when its place and its size are known
    {0x907cdc, 0xa9437bfd, false, "keep_in_picture(ctx.x[19]);"},
    // Just before a camera starts on its way to a new place
    {0x9238e4, 0xf00059e8, false, "follow_mouse(ctx.x[19]);"},
    // How much the right stick turns a camera in this step: for almost all of them, and for one with limits of its own
    {0x93c27c, 0xf9400008, false, "turn_with_mouse(ctx.x[19], u32(ctx.x[1]) != 0, u32(ctx.x[2]) != 0);"},
    {0x9492d0, 0xf9400008, false, "turn_with_mouse(ctx.x[19], u32(ctx.x[1]) != 0, u32(ctx.x[2]) != 0);"},
    // How much of the height of the picture an object fills, in percent. The game compares it with the limits of the object to
    // choose among up to four models, from the most to the least detailed.
    {0x962798, 0xbd02a260, false, "ctx.v[0].set_scalar_zero<float>(object_reach(ctx.v[0].f32_at(0)));"},
    // Metres from which an object is not drawn. 0: always drawn
    {0x9627b4, 0xbd429e61, false, "ctx.v[1].set_scalar_zero<float>(object_reach(ctx.v[1].f32_at(0)));"},
    // Metres from which a small object makes no shadow
    {0x96458c, 0xbd400901, false, "ctx.v[1].set_scalar_zero<float>(small_shadow_reach(ctx.v[1].f32_at(0)));"},
    // How soft the edges of the shadows are, for the shaders: when a place starts, when it changes, and for some materials
    {0x985ac8, 0xb9001c08, false, "shadow_edges(ctx.x[19], ctx.x[0] + 0x14ULL);"},
    {0x985afc, 0x2d028400, false, "shadow_edges(ctx.x[19], ctx.x[0] + 0x14ULL);"},
    {0x986518, 0xb9001c08, false, "shadow_edges(ctx.x[19], ctx.x[0] + 0x14ULL);"},
    {0x98654c, 0x2d028400, false, "shadow_edges(ctx.x[19], ctx.x[0] + 0x14ULL);"},
    // The place of the sun, metres away from the camera: when the shadows are placed and when their zones are
    {0x9873b4, 0xbd401661, false, "ctx.v[1].set_scalar_zero<float>(sun_place(ctx.x[19], ctx.v[1].f32_at(0)));"},
    // How far from what makes it a shadow starts, for the shaders, or the points of the picture would show on lit walls
    {0x9880dc, 0xb9000c08, false, "shadow_margins(ctx.x[19], ctx.x[0] + 0x4ULL);"},
    {0x9881d8, 0xb9000c08, false, "shadow_margins(ctx.x[19], ctx.x[0] + 0x4ULL);"},
    // Where the first two zones of the shadows end. Only those are drawn.
    {0x988344, 0x29432ac8, false,
     "ctx.x[8] = std::bit_cast<u32>(shadow_reach(ctx.x[22], 0)); ctx.x[10] = std::bit_cast<u32>(shadow_reach(ctx.x[22], 1));"},
    {0x988540, 0xbd4016c1, false, "ctx.v[1].set_scalar_zero<float>(sun_place(ctx.x[22], ctx.v[1].f32_at(0)));"},
    {0x988f50, 0xb9001e8a, false, "shadow_edges(ctx.x[24], ctx.x[20] + 0x14ULL);"},
    // The main loop: how long to show each picture and how far to move the game
    {0x99146c, 0xb7280168, true, "if (((ctx.x[8] >> 37) & 1ULL) != 0 && !scenes_at_60()) goto L_991498;"},
    // After it measures how long the last step took, unless it wants a fixed one
    {0x9914c0, 0xaa1403e0, false, "if (u32(ctx.x[28]) != 0) keep_scene_time();"},
    // Each step of the game: it goes to another place in the same way as its own menus, and fills the magic with its own function
    {0x9923b4, 0xa9be4ff4, false,
     "if (const auto place = place_to_go()) { const CpuContext before = ctx; ctx.x[0] = mem_read<u64>(g_image_base + 0x18668f8ULL); "
     "ctx.x[1] = place->phase; ctx.x[2] = place->name; sub_9935a8(ctx); ctx = before; } "
     "if (cheat_in_step()) { const CpuContext before = ctx; ctx.x[0] = mem_read<u64>(g_image_base + 0x18668d0ULL); ctx.x[1] = 0; "
     "sub_d912c4(ctx); ctx = before; }"},
    // Whether an object has a shadow: it shares an area of the place with the camera, or neither is in one
    {0xb51474, 0x1a9f17e0, false, "ctx.x[0] = shadow_from_outside(u32(ctx.x[0]));"},
    // What is done only in the first picture of a shot
    {0xb54f24, 0x1e201001, false, "ctx.v[1].set_scalar_zero<float>(scene_step(ctx.v[1].f32_at(0)));"},
    // Slow motion until a button is pressed: it counts two sixtieths a picture, except in a kind of scene that is at 60
    {0xb55970, 0x7100091f, false, "if (scene_base_step(2) == 1) fz = true;"},
    {0xb55ae4, 0x7100091f, false, "if (scene_base_step(2) == 1) fz = true;"},
    {0xb55b58, 0x7100091f, false, "if (scene_base_step(2) == 1) fz = true;"},
    // The marks that stop at the edges of the screen
    {0xb9f224, 0x97f5f931, false, "picture_to_interface(ctx.x[31] + 0x30ULL);"},
    // The pieces of a screen, which come one after another
    {0xb9f828, 0xaa0003f3, false, "layout_starts();"},
    {0xba046c, 0x9104c3ff, false, "layout_ends();"},
    {0xbb846c, 0xb9400102, false, "ctx.x[2] = halos_found(u32(ctx.x[2]));"},
    // A sign in a text, when its place in the picture is known
    {0xbd151c, 0xf9001660, false, "sign_of_text(ctx.x[19], ctx.x[24], u32(ctx.x[20]));"},
    // A piece of a screen: before looking for its picture, and after
    {0xbd1eac, 0xb9404c0a, false, "cut_of_piece(ctx.x[9], ctx.x[10]);"},
    {0xbd20d4, 0x320003e8, false, "piece_has_cut(ctx.x[0]);"},
    // The next character of a text
    {0xbd5d00, 0xd103c3a1, false, "place_of_character(ctx.x[1], ctx.x[0], mem_read<u64>(ctx.x[31] + 0x148ULL), ctx.x[15]);"},
    // The cone that tells what is in sight, also that of the shadows of the sun
    {0xdb61f8, 0x1e2c1001, false, "ctx.v[0].set_scalar_zero<float>(seen_angle(ctx.v[0].f32_at(0)));"},
    {0xdb6218, 0xbd406261, false, "ctx.v[1].set_scalar_zero<float>(picture_shape(ctx.v[1].f32_at(0)));"},
    // The angle and the shape of every camera, just before its projection is made
    {0xdb6310, 0x4ea41c85, false, "ctx.v[0].set_scalar_zero<float>(camera_angle(ctx.x[19], ctx.v[0].f32_at(0))); "
                                  "ctx.v[1].set_scalar_zero<float>(picture_shape(ctx.v[1].f32_at(0)));"},
    // How large a light should look, to know how much of it is hidden
    {0xe47ef0, 0xbd405a60, false, "ctx.v[0].set_scalar_zero<float>(seen_angle(ctx.v[0].f32_at(0)));"},
    {0xe47f08, 0xbd405e60, false, "ctx.v[0].set_scalar_zero<float>(picture_shape(ctx.v[0].f32_at(0)));"},
    // The same for the rest of the effects
    {0xe597bc, 0x6d4223e9, false, "keep_in_picture(ctx.x[19]);"},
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
