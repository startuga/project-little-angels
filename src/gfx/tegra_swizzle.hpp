#pragma once

#include "common/types.hpp"

#include <cstddef>
#include <vector>

namespace b2::gfx {

struct BlockLinearParams {
    u32 width = 1;            // mip 0 width in texels
    u32 height = 1;           // mip 0 height in texels
    u32 depth = 1;            // mip 0 depth in texels (1 for 2D/Array/Cube)
    u32 layers = 1;           // array layers (6 for Cube, 6*N for CubeArray)
    u32 mip_levels = 1;
    u32 block_w = 1;          // compression block width (1 for linear formats, 4 for BCn, 4..12 for ASTC)
    u32 block_h = 1;          // compression block height
    u32 bytes_per_block = 4;  // bytes per texel (uncompressed) or per block (BCn/ASTC)
    u32 gob_height_log2 = 4;  // 0..5 -> 1..32 GOBs per block vertically (default derived from height if > 5)
    u32 gob_depth_log2 = 0;   // 0..4 -> 1..16 GOBs per block in Z
};

// Default Switch/NVN GOB block height (log2) when packaged layout isn't explicitly set.
u32 default_gob_height_log2(u32 height_in_blocks);

// Byte offset of a specific mip level within a single array layer, plus that mip's block-linear byte size.
struct MipLayout {
    std::size_t offset_in_layer = 0;
    std::size_t swizzled_size = 0;
    u32 mip_w = 1;
    u32 mip_h = 1;
    u32 mip_d = 1;
    u32 blocks_x = 1;
    u32 blocks_y = 1;
    u32 gob_height = 1;
    u32 gob_depth = 1;
};

struct TextureBlockLinearLayout {
    std::vector<MipLayout> mips;
    std::size_t layer_stride = 0;
    std::size_t total_size = 0;
};

TextureBlockLinearLayout compute_block_linear_layout(const BlockLinearParams& p);

// Deswizzle a single mip slice (2D or 3D) from Tegra X1 Block-Linear into tightly-packed linear blocks.
void deswizzle_block_linear(
    const u8* src_swizzled,
    std::size_t src_size,
    u8* dst_linear,
    u32 blocks_x,
    u32 blocks_y,
    u32 depth,
    u32 bytes_per_block,
    u32 gob_height,
    u32 gob_depth = 1);

// Same, but only for some block rows of one depth slice. dst_linear receives the first of those rows.
void deswizzle_block_linear_rows(
    const u8* src_swizzled,
    std::size_t src_size,
    u8* dst_linear,
    u32 blocks_x,
    u32 blocks_y,
    u32 bytes_per_block,
    u32 gob_height,
    u32 gob_depth,
    u32 z,
    u32 first_row,
    u32 num_rows);

// Swizzle linear data into Tegra X1 Block-Linear (useful for unit tests and round-trip verification).
void swizzle_block_linear(
    const u8* src_linear,
    u8* dst_swizzled,
    std::size_t dst_size,
    u32 blocks_x,
    u32 blocks_y,
    u32 depth,
    u32 bytes_per_block,
    u32 gob_height,
    u32 gob_depth = 1);

}  // namespace b2::gfx
