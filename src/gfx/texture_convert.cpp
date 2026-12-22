#include "gfx/texture_convert.hpp"

#include "gfx/astc_decoder.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <thread>

namespace b2::gfx {

namespace {

// Bytes of one converted block row (the last one of an ASTC image may have fewer pixel rows).
u64 converted_row_size(const MipLayout& mip, u32 bytes_per_block, u32 block_h, TexelConversion conversion) {
    if (conversion == TexelConversion::AstcToRgba8) return static_cast<u64>(mip.mip_w) * block_h * 4u;
    const u64 row = static_cast<u64>(mip.blocks_x) * bytes_per_block;
    return conversion == TexelConversion::Rgba4ToRgba8 ? row * 2u : row;
}

void convert(const TextureRows& r) {
    const auto unpack = [&](u8* dst) {
        deswizzle_block_linear_rows(r.src, r.mip.swizzled_size, dst, r.mip.blocks_x, r.mip.blocks_y, r.bytes_per_block,
                                    r.mip.gob_height, r.mip.gob_depth, r.slice, r.first_row, r.num_rows);
    };
    if (r.conversion == TexelConversion::None) {
        unpack(r.dst);
        return;
    }
    thread_local std::vector<u8> blocks;
    blocks.resize(static_cast<std::size_t>(r.mip.blocks_x) * r.num_rows * r.bytes_per_block);
    unpack(blocks.data());
    if (r.conversion == TexelConversion::AstcToRgba8) {
        const u32 first_y = r.first_row * r.block_h;
        const u32 height = std::min(r.num_rows * r.block_h, r.mip.mip_h - first_y);
        decode_astc_image_2d(blocks.data(), blocks.size(), r.mip.mip_w, height, r.block_w, r.block_h, r.dst);
        return;
    }
    for (std::size_t i = 0; i < blocks.size() / 2u; ++i) {
        u16 px = 0;
        std::memcpy(&px, blocks.data() + i * 2u, 2);
        r.dst[i * 4 + 0] = static_cast<u8>(((px >> 12) & 0xFu) * 17u);
        r.dst[i * 4 + 1] = static_cast<u8>(((px >> 8) & 0xFu) * 17u);
        r.dst[i * 4 + 2] = static_cast<u8>(((px >> 4) & 0xFu) * 17u);
        r.dst[i * 4 + 3] = static_cast<u8>((px & 0xFu) * 17u);
    }
}

// Shares the pieces between this thread and the Windows thread pool (libc++ has no std::execution::par).
void convert_in_parallel(const std::vector<TextureRows>& list) {
    struct Shared {
        const std::vector<TextureRows>& list;
        std::atomic<std::size_t> next{0};
        void run() {
            for (std::size_t i = next++; i < list.size(); i = next++) convert(list[i]);
        }
    } shared{list};

    PTP_WORK work = CreateThreadpoolWork(
        [](PTP_CALLBACK_INSTANCE, PVOID context, PTP_WORK) { static_cast<Shared*>(context)->run(); }, &shared, nullptr);
    if (work) {
        const std::size_t helpers = std::min<std::size_t>(std::max(std::thread::hardware_concurrency(), 1u), list.size()) - 1;
        for (std::size_t i = 0; i < helpers; ++i) SubmitThreadpoolWork(work);
    }
    shared.run();
    if (work) {
        WaitForThreadpoolWorkCallbacks(work, TRUE);  // Drops helpers that have not started; no pieces are left for them
        CloseThreadpoolWork(work);
    }
}

}  // namespace

u64 converted_size(const MipLayout& mip, u32 bytes_per_block, TexelConversion conversion) {
    if (conversion == TexelConversion::AstcToRgba8) return static_cast<u64>(mip.mip_w) * mip.mip_h * mip.mip_d * 4u;
    return converted_row_size(mip, bytes_per_block, 1u, conversion) * mip.blocks_y * mip.mip_d;
}

void add_texture_rows(std::vector<TextureRows>& list, const TextureRows& whole) {
    constexpr u64 kPieceBytes = 64 * 1024;
    const u64 row_size = converted_row_size(whole.mip, whole.bytes_per_block, whole.block_h, whole.conversion);
    const u64 slice_size = converted_size(whole.mip, whole.bytes_per_block, whole.conversion) / whole.mip.mip_d;
    const u32 rows = static_cast<u32>(std::clamp<u64>(kPieceBytes / row_size, 1u, whole.mip.blocks_y));
    for (u32 z = 0; z < whole.mip.mip_d; ++z) {
        for (u32 y = 0; y < whole.mip.blocks_y; y += rows) {
            TextureRows piece = whole;
            piece.slice = z;
            piece.first_row = y;
            piece.num_rows = std::min(rows, whole.mip.blocks_y - y);
            piece.dst = whole.dst + z * slice_size + y * row_size;
            list.push_back(piece);
        }
    }
}

void convert_texture_rows(std::vector<TextureRows>& list) {
    constexpr std::size_t kMinParallelPieces = 8;
    if (list.size() < kMinParallelPieces) {
        std::for_each(list.begin(), list.end(), convert);
    } else {
        convert_in_parallel(list);
    }
    list.clear();
}

}  // namespace b2::gfx
