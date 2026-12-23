#pragma once

#include "common/types.hpp"

#include <algorithm>
#include <limits>

namespace b2::gfx {

inline constexpr u32 kGameWidth = 1280, kGameHeight = 720;  // The size the game draws at
// The one picture with all its shadows: up to 10 m away in the upper half, up to 40 m in the lower one
inline constexpr u32 kShadowWidth = 1024, kShadowHeight = 2048;

// How much larger than in the game a picture is: `height` lines for each 720, because 1080p is not a whole number of times 720p.
struct PictureScale {
    u32 height = kGameHeight;

    bool operator==(const PictureScale&) const = default;
    float factor() const { return static_cast<float>(height) / static_cast<float>(kGameHeight); }

    // Where a border between two pixels of the game goes. Rounding borders instead of sizes leaves no gaps between neighbours.
    i32 edge(i64 at) const {
        return static_cast<i32>(std::min<i64>((at * height + kGameHeight / 2) / kGameHeight, std::numeric_limits<i32>::max()));
    }

    // How many samples it would be in the game. What can be seen never becomes 0, which the game takes for hidden.
    u64 game_samples(u64 samples) const {
        const u64 drawn = u64{height} * height, native = u64{kGameHeight} * kGameHeight;
        return (samples * native + drawn - 1) / drawn;
    }
};

}  // namespace b2::gfx
