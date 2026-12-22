#pragma once

#include "common/types.hpp"

#include <cstddef>

namespace b2::gfx {

// Clean-room Khronos ASTC 2D LDR block decoder (4x4 through 12x12 -> RGBA8).
// Decodes a single 16-byte ASTC block into bw*bh RGBA8 pixels (row-major, stride bw*4).
void decode_astc_block_2d(const u8 block[16], u32 block_w, u32 block_h, u8* out_rgba);

// Decodes a linear array of ASTC 2D blocks (already deswizzled from Tegra block-linear)
// into a tightly-packed width * height * 4 RGBA8 image.
void decode_astc_image_2d(const u8* src_blocks, std::size_t src_size,
                          u32 width, u32 height, u32 block_w, u32 block_h,
                          u8* dst_rgba);

}  // namespace b2::gfx
