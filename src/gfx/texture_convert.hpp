#pragma once

#include "common/types.hpp"
#include "gfx/tegra_swizzle.hpp"

#include <vector>

namespace b2::gfx {

enum class TexelConversion : u8 {
    None,     // Only undo the block-linear layout
    AstcToRgba8,
    Rgba4ToRgba8,
};

// Some block rows of one depth slice, from the block-linear layout of the console to packed rows for the GPU copy.
struct TextureRows {
    const u8* src = nullptr;  // The whole mip level
    u8* dst = nullptr;        // Where these rows go
    MipLayout mip;
    u32 slice = 0;
    u32 first_row = 0;
    u32 num_rows = 0;
    u32 bytes_per_block = 4;
    u32 block_w = 1;
    u32 block_h = 1;
    TexelConversion conversion = TexelConversion::None;
};

// Size of a converted mip level, with all its depth slices.
u64 converted_size(const MipLayout& mip, u32 bytes_per_block, TexelConversion conversion);

// Splits a mip level into pieces that can be converted on different threads. `whole` gives everything but the rows.
void add_texture_rows(std::vector<TextureRows>& list, const TextureRows& whole);

// Converts all pieces, on several threads if there is enough work, and empties the list. A scene change converts
// hundreds of MB in one frame, which took a second on a single thread.
void convert_texture_rows(std::vector<TextureRows>& list);

}  // namespace b2::gfx
