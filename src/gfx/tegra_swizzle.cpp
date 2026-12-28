#include "gfx/tegra_swizzle.hpp"

#include <algorithm>
#include <cstring>
#include <iterator>

namespace b2::gfx {

namespace {

constexpr u32 kGobWidthBytes = 64;
constexpr u32 kGobHeightRows = 8;
constexpr u32 kGobBytes = kGobWidthBytes * kGobHeightRows;  // 512 bytes

inline u32 div_ceil(u32 a, u32 b) { return (a + b - 1u) / b; }

inline u32 shrink_gob_dim(u32 gob_dim, u32 dim_rows) {
    while (gob_dim > 1u && (gob_dim >> 1) * kGobHeightRows >= dim_rows) {
        gob_dim >>= 1;
    }
    return gob_dim;
}

inline u32 shrink_gob_depth(u32 gob_d, u32 depth) {
    while (gob_d > 1u && (gob_d >> 1) >= depth) {
        gob_d >>= 1;
    }
    return gob_d;
}

// Intra-GOB byte offset for (x_b in 0..63, y_g in 0..7) on Tegra X1 / Maxwell GM20B.
inline u32 intra_gob_offset(u32 x_b, u32 y_g) {
    return ((x_b & 0x20u) << 3) | ((y_g & 0x06u) << 5) | ((x_b & 0x10u) << 1) |
           ((y_g & 0x01u) << 4) | (x_b & 0x0Fu);
}

inline std::size_t align_up(std::size_t v, std::size_t a) {
    return (v + a - 1) & ~(a - 1);
}

}  // namespace

u32 default_gob_height_log2(u32 height_in_blocks) {
    // Switch NVN default: pick highest power-of-two GOB height <= 16 whose block height doesn't waste >2x.
    u32 gobs_y = div_ceil(height_in_blocks, kGobHeightRows);
    u32 log2_bh = 4;  // 16 GOBs (128 rows)
    while (log2_bh > 0 && (1u << (log2_bh - 1)) >= gobs_y) {
        --log2_bh;
    }
    return log2_bh;
}

TextureBlockLinearLayout compute_block_linear_layout(const BlockLinearParams& p) {
    TextureBlockLinearLayout out{};
    const u32 bw = std::max(1u, p.block_w);
    const u32 bh = std::max(1u, p.block_h);
    const u32 bpb = std::max(1u, p.bytes_per_block);
    const u32 mips = std::max(1u, p.mip_levels);
    const u32 layers = std::max(1u, p.layers);

    const u32 base_bh_log2 = (p.gob_height_log2 <= 5u)
                                 ? p.gob_height_log2
                                 : default_gob_height_log2(div_ceil(std::max(1u, p.height), bh));
    const u32 base_gob_h = 1u << base_bh_log2;
    const u32 base_gob_d = 1u << std::min(p.gob_depth_log2, 4u);

    std::size_t cursor = 0;
    out.mips.reserve(mips);

    for (u32 lvl = 0; lvl < mips; ++lvl) {
        const u32 mw = std::max(1u, p.width >> lvl);
        const u32 mh = std::max(1u, p.height >> lvl);
        const u32 md = std::max(1u, p.depth >> lvl);
        const u32 bx = div_ceil(mw, bw);
        const u32 by = div_ceil(mh, bh);

        const u32 mip_gh = shrink_gob_dim(base_gob_h, by);
        const u32 mip_gd = shrink_gob_depth(base_gob_d, md);

        const u32 gobs_x = div_ceil(bx * bpb, kGobWidthBytes);
        const u32 blocks_y = div_ceil(by, mip_gh * kGobHeightRows);
        const u32 blocks_z = div_ceil(md, mip_gd);
        const std::size_t sz = static_cast<std::size_t>(gobs_x) * blocks_y * blocks_z * mip_gh * mip_gd * kGobBytes;

        MipLayout ml{};
        ml.offset_in_layer = cursor;
        ml.swizzled_size = sz;
        ml.mip_w = mw;
        ml.mip_h = mh;
        ml.mip_d = md;
        ml.blocks_x = bx;
        ml.blocks_y = by;
        ml.gob_height = mip_gh;
        ml.gob_depth = mip_gd;
        out.mips.push_back(ml);

        cursor += sz;
    }

    // Layer alignment in NVN is aligned to the mip 0 block height * depth * 512 bytes.
    const std::size_t layer_align = static_cast<std::size_t>(base_gob_h) * base_gob_d * kGobBytes;
    out.layer_stride = align_up(cursor, std::max<std::size_t>(layer_align, kGobBytes));
    out.total_size = out.layer_stride * layers;
    return out;
}

void deswizzle_block_linear(
    const u8* src_swizzled,
    std::size_t src_size,
    u8* dst_linear,
    u32 blocks_x,
    u32 blocks_y,
    u32 depth,
    u32 bytes_per_block,
    u32 gob_height,
    u32 gob_depth) {
    const std::size_t slice_bytes = static_cast<std::size_t>(blocks_x) * blocks_y * bytes_per_block;
    for (u32 z = 0; z < depth; ++z) {
        deswizzle_block_linear_rows(src_swizzled, src_size, dst_linear ? dst_linear + z * slice_bytes : nullptr, blocks_x, blocks_y,
                                    bytes_per_block, gob_height, gob_depth, z, 0, blocks_y);
    }
}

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
    u32 num_rows) {
    if (!src_swizzled || !dst_linear || blocks_x == 0 || blocks_y == 0) return;
    gob_height = std::max(1u, gob_height);
    gob_depth = std::max(1u, gob_depth);

    const u32 row_bytes = blocks_x * bytes_per_block;
    const u32 gobs_x = div_ceil(row_bytes, kGobWidthBytes);
    const u32 num_blocks_y = div_ceil(blocks_y, gob_height * kGobHeightRows);
    const u32 gobs_per_block = gob_height * gob_depth;
    const u32 blk_z = z / gob_depth;
    const u32 gz_in_blk = z % gob_depth;

    for (u32 y = first_row; y < first_row + num_rows; ++y) {
        const u32 gob_y_total = y >> 3;
        const u32 y_in_gob = y & 7u;
        const u32 blk_y = gob_y_total / gob_height;
        const u32 gy_in_blk = gob_y_total % gob_height;
        const std::size_t row_block_base = (static_cast<std::size_t>(blk_z) * num_blocks_y + blk_y) * gobs_x;
        const u32 gob_yz_in_blk = gz_in_blk * gob_height + gy_in_blk;

        u8* dst_row = dst_linear + static_cast<std::size_t>(y - first_row) * row_bytes;

        // The bytes of a GOB come 16 at a time. Most of a row are whole GOBs, and for those the places inside are the same.
        const std::size_t first_gob = row_block_base * gobs_per_block + gob_yz_in_blk;
        u32 inside[kGobWidthBytes / 16u];
        for (u32 i = 0; i < std::size(inside); ++i) inside[i] = intra_gob_offset(i * 16u, y_in_gob);
        u32 x_byte = 0;
        for (; x_byte + kGobWidthBytes <= row_bytes; x_byte += kGobWidthBytes) {
            const std::size_t gob = (first_gob + static_cast<std::size_t>(x_byte / kGobWidthBytes) * gobs_per_block) * kGobBytes;
            if (gob + kGobBytes > src_size) break;
            for (u32 i = 0; i < std::size(inside); ++i) std::memcpy(dst_row + x_byte + i * 16u, src_swizzled + gob + inside[i], 16);
        }
        while (x_byte < row_bytes) {
            const u32 gob_x = x_byte >> 6;
            const u32 x_in_gob = x_byte & 63u;
            const u32 chunk = std::min<u32>(16u - (x_in_gob & 15u), row_bytes - x_byte);
            const std::size_t gob_idx = (row_block_base + gob_x) * gobs_per_block + gob_yz_in_blk;
            const std::size_t src_off = (gob_idx << 9) + intra_gob_offset(x_in_gob, y_in_gob);
            if (src_off + chunk <= src_size) {
                std::memcpy(dst_row + x_byte, src_swizzled + src_off, chunk);
            } else {
                std::memset(dst_row + x_byte, 0, chunk);
            }
            x_byte += chunk;
        }
    }
}

void swizzle_block_linear(
    const u8* src_linear,
    u8* dst_swizzled,
    std::size_t dst_size,
    u32 blocks_x,
    u32 blocks_y,
    u32 depth,
    u32 bytes_per_block,
    u32 gob_height,
    u32 gob_depth) {
    if (!src_linear || !dst_swizzled || blocks_x == 0 || blocks_y == 0 || depth == 0) return;
    gob_height = std::max(1u, gob_height);
    gob_depth = std::max(1u, gob_depth);

    const u32 row_bytes = blocks_x * bytes_per_block;
    const u32 gobs_x = div_ceil(row_bytes, kGobWidthBytes);
    const u32 num_blocks_y = div_ceil(blocks_y, gob_height * kGobHeightRows);
    const u32 gobs_per_block = gob_height * gob_depth;

    for (u32 z = 0; z < depth; ++z) {
        const u32 blk_z = z / gob_depth;
        const u32 gz_in_blk = z % gob_depth;
        for (u32 y = 0; y < blocks_y; ++y) {
            const u32 gob_y_total = y >> 3;
            const u32 y_in_gob = y & 7u;
            const u32 blk_y = gob_y_total / gob_height;
            const u32 gy_in_blk = gob_y_total % gob_height;
            const std::size_t row_block_base = (static_cast<std::size_t>(blk_z) * num_blocks_y + blk_y) * gobs_x;
            const u32 gob_yz_in_blk = gz_in_blk * gob_height + gy_in_blk;

            const u8* src_row = src_linear + (static_cast<std::size_t>(z) * blocks_y + y) * row_bytes;

            u32 x_byte = 0;
            while (x_byte < row_bytes) {
                const u32 gob_x = x_byte >> 6;
                const u32 x_in_gob = x_byte & 63u;
                const u32 chunk = std::min<u32>(16u - (x_in_gob & 15u), row_bytes - x_byte);
                const std::size_t gob_idx = (row_block_base + gob_x) * gobs_per_block + gob_yz_in_blk;
                const std::size_t dst_off = (gob_idx << 9) + intra_gob_offset(x_in_gob, y_in_gob);
                if (dst_off + chunk <= dst_size) {
                    std::memcpy(dst_swizzled + dst_off, src_row + x_byte, chunk);
                }
                x_byte += chunk;
            }
        }
    }
}

}  // namespace b2::gfx
