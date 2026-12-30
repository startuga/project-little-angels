#pragma once

#include "common/types.hpp"

#include <algorithm>
#include <limits>

namespace b2::gfx {

inline constexpr u32 kGameWidth = 1280, kGameHeight = 720;  // The size the game draws at
// The one picture with all its shadows: near the camera in the upper half, often up to 10 m, and up to 20 or 40 m in the lower
// one. Both reach farther if the user chose so.
inline constexpr u32 kShadowWidth = 1024, kShadowHeight = 2048;

// How much larger than in the game a picture is: what 1280x720 pixels of the game become, because 1080p is not a whole number of
// times 720p. The width grows more than the height when the screen is wider than the one of the console.
struct PictureScale {
    u32 width = kGameWidth, height = kGameHeight;

    bool operator==(const PictureScale&) const = default;
    float factor() const { return static_cast<float>(height) / static_cast<float>(kGameHeight); }
    bool wide() const { return u64{width} * kGameHeight != u64{height} * kGameWidth; }
    float wider() const { return static_cast<float>(width) / (static_cast<float>(kGameWidth) * factor()); }  // 1 in the shape of the game
    // Where the 16:9 middle starts, for what the game places on its 1280x720 pixels and must keep its shape
    float middle() const { return (static_cast<float>(width) - static_cast<float>(kGameWidth) * factor()) / 2.0f; }

    // Where a border between two pixels of the game goes. Rounding borders instead of sizes leaves no gaps between neighbours.
    i32 edge_x(i64 at) const { return edge(at, width, kGameWidth); }
    i32 edge_y(i64 at) const { return edge(at, height, kGameHeight); }

    // How many samples it would be in the game. What can be seen never becomes 0, which the game takes for hidden.
    u64 game_samples(u64 samples) const {
        const u64 drawn = u64{width} * height, native = u64{kGameWidth} * kGameHeight;
        return (samples * native + drawn - 1) / drawn;
    }

private:
    static i32 edge(i64 at, u32 size, u32 game_size) {
        return static_cast<i32>(std::min<i64>((at * size + game_size / 2) / game_size, std::numeric_limits<i32>::max()));
    }
};

struct PictureShape {
    u32 width = 16, height = 9;

    bool operator==(const PictureShape&) const = default;
};

// That of a screen, but never narrower than the one of the game, nor more than twice as wide. 1366x768 counts as 16:9.
inline PictureShape shape_of_screen(u32 width, u32 height) {
    if (u64{width} * 9 * 100 <= u64{height} * 16 * 101) return {};
    if (u64{width} * 9 >= u64{height} * 32) return {32, 9};
    return {width, height};
}

// The memory of all the pictures of the whole screen, counted in those of the game, which has 15 of 4 bytes per pixel. With HDR the 3
// of the window take twice as much, and there are 2 more like them. When the 3D scene has its light too, the 9 of the scene also take
// twice as much, and instead of those 2 there are its 2 copies cut at white.
constexpr u32 screen_pictures(bool hdr, bool scene_light) { return !hdr ? 15 : scene_light ? 15 + 3 + 9 + 2 : 15 + 3 + 2 * 2; }
// And what an upscaler takes, of which the most is for its own work. The 3D scene is smaller than that count says.
constexpr u32 kUpscalerPictures = 12;

// The internal resolution, up to `wanted` lines, for a card with pictures up to `widest` and this much memory. The `pictures` of the
// whole screen get at most half of it: what does not fit goes to the memory of the PC, which is slow, and a picture that does not
// fit there either is smaller than the others, and what the game draws in both comes out wrong.
inline PictureScale largest_internal_size(u32 wanted, PictureShape shape, u32 widest, u64 card_memory, u32 pictures = screen_pictures(false, false)) {
    const auto of_height = [&](u32 h) { return PictureScale{static_cast<u32>((u64{h} * shape.width + shape.height / 2) / shape.height), h}; };
    PictureScale size = of_height(std::min<u32>(wanted, static_cast<u32>(u64{widest} * shape.height / shape.width)));
    while (size.height > kGameHeight && u64{pictures} * 4 * size.width * size.height > card_memory / 2) size = of_height(size.height - 9);
    return size.height > kGameHeight ? size : of_height(kGameHeight);
}

}  // namespace b2::gfx
