#include "gfx/ambient_occlusion.hpp"
#include "gfx/astc_decoder.hpp"
#include "gfx/button_icons.hpp"
#include "gfx/gpu_caps.hpp"
#include "gfx/image_memory.hpp"
#include "gfx/larger_pictures.hpp"
#include "gfx/maxwell_shader.hpp"
#include "gfx/nvn_types.hpp"
#include "gfx/nvn_vulkan.hpp"
#include "gfx/picture_motion.hpp"
#include "gfx/picture_presenter.hpp"
#include "gfx/picture_scale.hpp"
#include "gfx/shader_parts.hpp"
#include "gfx/tegra_swizzle.hpp"
#include "gfx/texture_convert.hpp"
#include "gfx/texture_decoder.hpp"
#include "gfx/vk_context.hpp"
#include "gfx/window_output.hpp"
#include "runtime/memory.hpp"

#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <new>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_fails = 0;

void check(bool cond, const char* expr, int line) {
    if (!cond) {
        std::fprintf(stderr, "FAIL (line %d): %s\n", line, expr);
        ++g_fails;
    }
}
#define CHECK(x) check((x), #x, __LINE__)

void test_tegra_swizzle_roundtrip() {
    // 1. RGBA8 128x64 (uncompressed 4 Bpp)
    {
        b2::gfx::BlockLinearParams p{};
        p.width = 128;
        p.height = 64;
        p.mip_levels = 4;
        p.bytes_per_block = 4;
        p.gob_height_log2 = 3;  // 8 GOBs
        const auto layout = b2::gfx::compute_block_linear_layout(p);
        CHECK(layout.mips.size() == 4);
        CHECK(layout.mips[0].blocks_x == 128 && layout.mips[0].blocks_y == 64);

        const auto& m0 = layout.mips[0];
        std::vector<b2::u8> linear(m0.blocks_x * m0.blocks_y * 4);
        for (std::size_t i = 0; i < linear.size(); ++i) linear[i] = static_cast<b2::u8>((i * 37u + 13u) & 0xFFu);

        std::vector<b2::u8> swizzled(m0.swizzled_size, 0xCCu);
        b2::gfx::swizzle_block_linear(linear.data(), swizzled.data(), swizzled.size(),
                                      m0.blocks_x, m0.blocks_y, 1, 4, m0.gob_height, m0.gob_depth);

        // Must actually permute bytes (not identity)
        CHECK(std::memcmp(linear.data(), swizzled.data(), std::min(linear.size(), swizzled.size())) != 0);

        std::vector<b2::u8> unswizzled(linear.size(), 0);
        b2::gfx::deswizzle_block_linear(swizzled.data(), swizzled.size(), unswizzled.data(),
                                        m0.blocks_x, m0.blocks_y, 1, 4, m0.gob_height, m0.gob_depth);
        CHECK(unswizzled == linear);
    }

    // 2. Non-power-of-two BC7 (4x4, 16 bytes/block): 300x180 -> 75x45 blocks
    {
        b2::gfx::BlockLinearParams p{};
        p.width = 300;
        p.height = 180;
        p.block_w = 4;
        p.block_h = 4;
        p.bytes_per_block = 16;
        p.gob_height_log2 = 2;  // 4 GOBs
        const auto layout = b2::gfx::compute_block_linear_layout(p);
        const auto& m0 = layout.mips[0];
        CHECK(m0.blocks_x == 75 && m0.blocks_y == 45);

        std::vector<b2::u8> linear(m0.blocks_x * m0.blocks_y * 16);
        for (std::size_t i = 0; i < linear.size(); ++i) linear[i] = static_cast<b2::u8>((i * 19u + 7u) & 0xFFu);

        std::vector<b2::u8> swizzled(m0.swizzled_size, 0);
        b2::gfx::swizzle_block_linear(linear.data(), swizzled.data(), swizzled.size(),
                                      m0.blocks_x, m0.blocks_y, 1, 16, m0.gob_height, m0.gob_depth);

        std::vector<b2::u8> unswizzled(linear.size(), 0);
        b2::gfx::deswizzle_block_linear(swizzled.data(), swizzled.size(), unswizzled.data(),
                                        m0.blocks_x, m0.blocks_y, 1, 16, m0.gob_height, m0.gob_depth);
        CHECK(unswizzled == linear);

        // Without the end of the source, what is missing is zero and the rest stays
        b2::gfx::deswizzle_block_linear(swizzled.data(), swizzled.size() / 2 + 40, unswizzled.data(), m0.blocks_x, m0.blocks_y, 1, 16, m0.gob_height, m0.gob_depth);
        std::size_t kept = 0, missing = 0;
        for (std::size_t i = 0; i < linear.size(); i += 16) {
            kept += std::memcmp(&unswizzled[i], &linear[i], 16) == 0;
            missing += std::all_of(&unswizzled[i], &unswizzled[i] + 16, [](b2::u8 v) { return v == 0; });
        }
        CHECK(kept + missing == linear.size() / 16 && kept > missing && missing > linear.size() / 16 / 4);
    }

    // 3. 3D texture R8 (32x16x8, gob_depth=4)
    {
        b2::gfx::BlockLinearParams p{};
        p.width = 32;
        p.height = 16;
        p.depth = 8;
        p.bytes_per_block = 1;
        p.gob_height_log2 = 1;
        p.gob_depth_log2 = 2;
        const auto layout = b2::gfx::compute_block_linear_layout(p);
        const auto& m0 = layout.mips[0];

        std::vector<b2::u8> linear(32 * 16 * 8);
        for (std::size_t i = 0; i < linear.size(); ++i) linear[i] = static_cast<b2::u8>(i ^ 0x5Au);

        std::vector<b2::u8> swizzled(m0.swizzled_size, 0);
        b2::gfx::swizzle_block_linear(linear.data(), swizzled.data(), swizzled.size(),
                                      m0.blocks_x, m0.blocks_y, m0.mip_d, 1, m0.gob_height, m0.gob_depth);
        std::vector<b2::u8> unswizzled(linear.size(), 0);
        b2::gfx::deswizzle_block_linear(swizzled.data(), swizzled.size(), unswizzled.data(),
                                        m0.blocks_x, m0.blocks_y, m0.mip_d, 1, m0.gob_height, m0.gob_depth);
        CHECK(unswizzled == linear);
    }
}

void test_astc_decoder() {
    // 1. ASTC 8x8 Void-Extent constant color block (R=0x12, G=0x56, B=0x9A, A=0xFE)
    {
        b2::u8 blk[16]{};
        blk[0] = 0xFC;  // bits[8:0] = 0x1FC (2D void-extent)
        blk[1] = 0xFD;
        blk[2] = 0xFF;
        blk[3] = 0xFF;
        blk[4] = 0xFF;
        blk[5] = 0xFF;
        blk[6] = 0xFF;
        blk[7] = 0xFF;
        const b2::u16 rgba16[4] = {0x1212u, 0x5656u, 0x9A9Au, 0xFEFEu};
        std::memcpy(blk + 8, rgba16, 8);

        std::array<b2::u8, 8 * 8 * 4> out{};
        b2::gfx::decode_astc_block_2d(blk, 8, 8, out.data());
        for (int i = 0; i < 64; ++i) {
            CHECK(out[i * 4 + 0] == 0x12u);
            CHECK(out[i * 4 + 1] == 0x56u);
            CHECK(out[i * 4 + 2] == 0x9Au);
            CHECK(out[i * 4 + 3] == 0xFEu);
        }
    }

    // 2. ASTC 4x4 1-partition CEM 8 (LDR RGB direct), 4x4 weight grid, 1-bit weights (all 0 vs all 1)
    {
        // Block mode: D=0, H=0, B=0 (W=4), A=2 (H=4), R=2 (1b weights):
        // m[1:0]=R2R1=01, m[3:2]=00, m[4]=R0=0, m[6:5]=A=2, m[8:7]=B=0, m[10:9]=00 => 0x0041
        // Wait: 16 weights * 1 bit = 16 bits (< 24 min), so use R=4 (2b weights -> 32 bits):
        // m[1:0]=10, m[3:2]=00, m[4]=0, m[6:5]=2, m[8:7]=0 => 0x0042!
        // Partitions: bits[12:11]=00 (1 partition); CEM: bits[16:13]=8 (LDR RGB direct, 6 values, 8-bit = 48 bits!)
        // Remaining bits: 128 - 17 - 32 = 79 >= 48 -> color range = 8-bit (255)!
        // Endpoint values at bits[17..64]: r0=0x10, r1=0xF0, g0=0x20, g1=0xE0, b0=0x30, b1=0xD0
        b2::u64 lo = 0x0042ULL | (8ULL << 13);
        const b2::u8 vals[6] = {0x10, 0xF0, 0x20, 0xE0, 0x30, 0xD0};
        b2::u64 hi = 0;
        for (int i = 0; i < 6; ++i) {
            const b2::u32 pos = 17u + i * 8u;
            if (pos + 8u <= 64u) {
                lo |= static_cast<b2::u64>(vals[i]) << pos;
            } else {
                const b2::u32 lo_b = 64u - pos;
                lo |= static_cast<b2::u64>(vals[i]) << pos;
                hi |= static_cast<b2::u64>(vals[i]) >> lo_b;
            }
        }
        // All weights = 0 -> every pixel == (0x10, 0x20, 0x30, 0xFF)
        b2::u8 blk[16]{};
        std::memcpy(blk, &lo, 8);
        std::memcpy(blk + 8, &hi, 8);
        std::array<b2::u8, 4 * 4 * 4> out{};
        b2::gfx::decode_astc_block_2d(blk, 4, 4, out.data());
        CHECK(out[0] == 0x10 && out[1] == 0x20 && out[2] == 0x30 && out[3] == 0xFF);
        CHECK(out[60] == 0x10 && out[61] == 0x20 && out[62] == 0x30 && out[63] == 0xFF);

        // Set all 32 weight bits at top of block (bits 96..127) to 1 -> all weights = 64 -> endpoint 1!
        hi |= 0xFFFFFFFF00000000ULL;
        std::memcpy(blk + 8, &hi, 8);
        b2::gfx::decode_astc_block_2d(blk, 4, 4, out.data());
        CHECK(out[0] == 0xF0 && out[1] == 0xE0 && out[2] == 0xD0 && out[3] == 0xFF);
        CHECK(out[60] == 0xF0 && out[61] == 0xE0 && out[62] == 0xD0 && out[63] == 0xFF);
    }

    // 3. Multi-block non-power-of-two 10x10 image with 8x8 blocks (2x2 blocks cropped to 10x10)
    {
        b2::u8 blocks[4 * 16]{};
        for (int i = 0; i < 4; ++i) {
            b2::u8* b = blocks + i * 16;
            b[0] = 0xFC; b[1] = 0xFD;
            std::memset(b + 2, 0xFF, 6);
            const b2::u16 c[4] = {static_cast<b2::u16>((i + 1) * 0x2020u), 0x4040u, 0x8080u, 0xFFFFu};
            std::memcpy(b + 8, c, 8);
        }
        std::vector<b2::u8> img(10 * 10 * 4, 0);
        b2::gfx::decode_astc_image_2d(blocks, sizeof(blocks), 10, 10, 8, 8, img.data());
        CHECK(img[(0 * 10 + 0) * 4 + 0] == 0x20u);  // block (0,0)
        CHECK(img[(0 * 10 + 9) * 4 + 0] == 0x40u);  // block (1,0)
        CHECK(img[(9 * 10 + 0) * 4 + 0] == 0x60u);  // block (0,1)
        CHECK(img[(9 * 10 + 9) * 4 + 0] == 0x80u);  // block (1,1)
    }

    // 4. An image of many blocks, where every block has its own color
    {
        constexpr b2::u32 kW = 250, kH = 131, kBlocksX = 63, kBlocksY = 33;
        std::vector<b2::u8> blocks(kBlocksX * kBlocksY * 16);
        for (b2::u32 i = 0; i < kBlocksX * kBlocksY; ++i) {
            b2::u8* b = blocks.data() + i * 16;
            b[0] = 0xFC;
            b[1] = 0xFD;
            std::memset(b + 2, 0xFF, 6);
            const b2::u16 c[4] = {static_cast<b2::u16>((i & 0xFFu) * 0x101u), static_cast<b2::u16>((i >> 8) * 0x101u), 0, 0xFFFFu};
            std::memcpy(b + 8, c, 8);
        }
        std::vector<b2::u8> img(kW * kH * 4, 0xCC);
        b2::gfx::decode_astc_image_2d(blocks.data(), blocks.size(), kW, kH, 4, 4, img.data());
        b2::u32 wrong = 0;
        for (b2::u32 y = 0; y < kH; ++y) {
            for (b2::u32 x = 0; x < kW; ++x) {
                const b2::u32 i = (y / 4) * kBlocksX + x / 4;
                const b2::u8* px = &img[(y * kW + x) * 4];
                if (px[0] != (i & 0xFFu) || px[1] != (i >> 8) || px[2] != 0 || px[3] != 0xFF) ++wrong;
            }
        }
        CHECK(wrong == 0);
    }
}

// Textures are converted in pieces on several threads. The result must be the same as converting each slice at once.
void test_texture_convert() {
    using b2::gfx::TexelConversion;
    struct Case {
        b2::gfx::BlockLinearParams params;
        TexelConversion conversion;
    };
    const auto params = [](b2::u32 w, b2::u32 h, b2::u32 d, b2::u32 block_w, b2::u32 block_h, b2::u32 bytes) {
        b2::gfx::BlockLinearParams p;
        p.width = w;
        p.height = h;
        p.depth = d;
        p.mip_levels = 5;
        p.block_w = block_w;
        p.block_h = block_h;
        p.bytes_per_block = bytes;
        p.gob_height_log2 = 3;
        p.gob_depth_log2 = d > 1 ? 2 : 0;
        return p;
    };
    const Case cases[] = {
        {params(1021, 515, 1, 4, 4, 16), TexelConversion::None},
        {params(130, 70, 9, 1, 1, 4), TexelConversion::None},
        {params(603, 397, 1, 8, 8, 16), TexelConversion::AstcToRgba8},
        {params(90, 61, 5, 5, 4, 16), TexelConversion::AstcToRgba8},
        {params(300, 211, 1, 1, 1, 2), TexelConversion::Rgba4ToRgba8},
    };
    for (const Case& c : cases) {
        const auto layout = b2::gfx::compute_block_linear_layout(c.params);
        std::vector<b2::u8> src(layout.total_size);
        b2::u32 seed = 1;
        for (b2::u8& v : src) v = static_cast<b2::u8>((seed = seed * 1664525u + 1013904223u) >> 24);

        std::vector<b2::gfx::TextureRows> pieces;
        std::vector<std::vector<b2::u8>> got(layout.mips.size()), want(layout.mips.size());
        for (std::size_t i = 0; i < layout.mips.size(); ++i) {
            const auto& m = layout.mips[i];
            const b2::u32 bytes = c.params.bytes_per_block;
            got[i].assign(b2::gfx::converted_size(m, bytes, c.conversion), 0xCC);
            b2::gfx::TextureRows whole{};
            whole.src = src.data() + m.offset_in_layer;
            whole.dst = got[i].data();
            whole.mip = m;
            whole.bytes_per_block = bytes;
            whole.block_w = c.params.block_w;
            whole.block_h = c.params.block_h;
            whole.conversion = c.conversion;
            b2::gfx::add_texture_rows(pieces, whole);

            const std::size_t slice = static_cast<std::size_t>(m.blocks_x) * m.blocks_y * bytes;
            std::vector<b2::u8> blocks(slice * m.mip_d);
            b2::gfx::deswizzle_block_linear(whole.src, m.swizzled_size, blocks.data(), m.blocks_x, m.blocks_y, m.mip_d, bytes,
                                            m.gob_height, m.gob_depth);
            if (c.conversion == TexelConversion::None) {
                want[i] = blocks;
            } else if (c.conversion == TexelConversion::Rgba4ToRgba8) {
                for (std::size_t p = 0; p < blocks.size(); p += 2) {
                    for (b2::u8 nibble : {blocks[p + 1] >> 4, blocks[p + 1] & 15, blocks[p] >> 4, blocks[p] & 15}) {
                        want[i].push_back(static_cast<b2::u8>(nibble * 17));
                    }
                }
            } else {
                const std::size_t image = static_cast<std::size_t>(m.mip_w) * m.mip_h * 4;
                want[i].resize(image * m.mip_d);
                for (b2::u32 z = 0; z < m.mip_d; ++z) {
                    b2::gfx::decode_astc_image_2d(blocks.data() + z * slice, slice, m.mip_w, m.mip_h, c.params.block_w,
                                                  c.params.block_h, want[i].data() + z * image);
                }
            }
        }
        b2::gfx::convert_texture_rows(pieces);
        CHECK(pieces.empty());
        CHECK(got == want);
    }
}

// Images that share a memory block must never overlap, and freed space must be usable again.
void test_image_memory(b2::gfx::VkContext& vk) {
    using Allocation = b2::gfx::ImageMemory::Allocation;
    b2::gfx::ImageMemory memory;
    std::vector<Allocation> live;
    b2::u32 seed = 7, overlaps = 0, misaligned = 0;
    const auto next = [&](b2::u32 n) { return ((seed = seed * 1664525u + 1013904223u) >> 8) % n; };
    for (int step = 0; step < 3000; ++step) {
        if (live.size() > 300 || (!live.empty() && next(3) == 0)) {
            const std::size_t i = next(static_cast<b2::u32>(live.size()));
            memory.release(vk.device(), live[i]);
            live[i] = live.back();
            live.pop_back();
            continue;
        }
        VkMemoryRequirements req{};
        req.size = 1 + next(next(8) == 0 ? 4u << 20 : 64u << 10);
        req.alignment = VkDeviceSize{1} << (8 + next(9));
        req.memoryTypeBits = ~0u;
        const Allocation a = memory.allocate(vk, req, true);
        CHECK(a.memory != VK_NULL_HANDLE);
        if (a.offset % req.alignment != 0) ++misaligned;
        for (const Allocation& b : live) {
            if (a.memory == b.memory && a.offset < b.offset + b.size && b.offset < a.offset + a.size) ++overlaps;
        }
        live.push_back(a);
    }
    CHECK(overlaps == 0);
    CHECK(misaligned == 0);
    for (const Allocation& a : live) memory.release(vk.device(), a);

    // The freed pieces have merged: four 16 MiB images fit in one 64 MiB block again.
    VkMemoryRequirements req{16ULL << 20, 1024, ~0u};
    Allocation big[4];
    for (Allocation& a : big) a = memory.allocate(vk, req, true);
    for (const Allocation& a : big) CHECK(a.memory == big[0].memory);
    const Allocation own = memory.allocate(vk, req, false);
    CHECK(own.memory != VK_NULL_HANDLE && own.memory != big[0].memory && own.offset == 0);
    memory.release(vk.device(), own);
    for (const Allocation& a : big) memory.release(vk.device(), a);
    memory.shutdown(vk.device());
}

// Small images share blocks in the memory of the PC too, where they go when the graphics card is full.
void test_image_memory_of_a_full_card(b2::gfx::VkContext& vk) {
    static const auto real_allocate = vkAllocateMemory;
    static b2::u32 pc_type, granted = 0;
    pc_type = vk.find_memory_type(~0u, 0, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (pc_type == UINT32_MAX) {
        std::printf("  [image memory] the card has no memory of its own, skipped\n");
        return;
    }
    vkAllocateMemory = [](VkDevice dev, const VkMemoryAllocateInfo* info, const VkAllocationCallbacks* callbacks, VkDeviceMemory* out) {
        if (info->memoryTypeIndex != pc_type) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        ++granted;
        return real_allocate(dev, info, callbacks, out);
    };
    b2::gfx::ImageMemory memory;
    std::vector<b2::gfx::ImageMemory::Allocation> live;
    const VkMemoryRequirements req{1ULL << 20, 1024, ~0u};
    for (int i = 0; i < 200; ++i) live.push_back(memory.allocate(vk, req, true));
    for (const auto& a : live) CHECK(a.memory != VK_NULL_HANDLE);
    CHECK(granted == 4);  // Of 64 MiB each
    live.push_back(memory.allocate(vk, req, false));
    CHECK(live.back().memory != VK_NULL_HANDLE && live.back().block == nullptr);
    for (const auto& a : live) memory.release(vk.device(), a);
    memory.shutdown(vk.device());

    vkAllocateMemory = [](VkDevice, const VkMemoryAllocateInfo*, const VkAllocationCallbacks*, VkDeviceMemory*) { return VK_ERROR_OUT_OF_DEVICE_MEMORY; };
    CHECK(memory.allocate(vk, req, true).memory == VK_NULL_HANDLE);
    vkAllocateMemory = real_allocate;
}

// A buffer that stays mapped, and where
b2::u8* new_buffer(b2::gfx::VkContext& vk, VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer& buffer, VkDeviceMemory& bytes) {
    auto ci = b2::gfx::vk_init<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
    ci.size = size;
    ci.usage = usage;
    vkCreateBuffer(vk.device(), &ci, nullptr, &buffer);
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(vk.device(), buffer, &req);
    auto ai = b2::gfx::vk_init<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = vk.find_memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    vkAllocateMemory(vk.device(), &ai, nullptr, &bytes);
    vkBindBufferMemory(vk.device(), buffer, bytes, 0);
    void* mapped = nullptr;
    vkMapMemory(vk.device(), bytes, 0, VK_WHOLE_SIZE, 0, &mapped);
    return static_cast<b2::u8*>(mapped);
}

// The graphics card must give the same pixels as the CPU, for every size of block. Random blocks have all kinds of contents.
void test_texture_decoder(b2::gfx::VkContext& vk) {
    using b2::gfx::TextureDecoder;
    using b2::gfx::vk_init;
    using b2::u32;
    constexpr u32 kSizes[][2] = {{4, 4}, {5, 4}, {5, 5}, {6, 5}, {6, 6}, {8, 5}, {8, 6}, {8, 8}, {10, 5}, {10, 6}, {10, 8}, {10, 10}, {12, 10}, {12, 12}};
    constexpr u32 kAcross = 90, kDown = 70;
    constexpr VkDeviceSize kSlice = 1u << 20;
    VkBuffer blocks = VK_NULL_HANDLE, down = VK_NULL_HANDLE;
    VkDeviceMemory blocks_memory = VK_NULL_HANDLE, down_memory = VK_NULL_HANDLE;
    b2::u8* const written = new_buffer(vk, 2 * kSlice, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, blocks, blocks_memory);
    const b2::u8* const read = new_buffer(vk, VkDeviceSize{12 * 12 * 4} * kAcross * kDown * 3, VK_BUFFER_USAGE_TRANSFER_DST_BIT, down, down_memory);
    TextureDecoder decoder;
    CHECK(!decoder.ready() && decoder.start(vk, blocks, kSlice) && decoder.ready());
    if (!decoder.ready()) return;
    b2::gfx::ImageMemory memory;

    b2::u64 seed = 1;
    u32 command_buffer = 0;
    for (const auto& [block_w, block_h] : kSizes) {
        // All the levels, down to one pixel, for one layer or for two. Not all pixels of the last blocks are used.
        TextureDecoder::Texture t;
        t.width = kAcross * block_w - 3;
        t.height = kDown * block_h - 2;
        t.levels = static_cast<u32>(std::bit_width(std::max(t.width, t.height)));
        t.layers = 1 + block_w % 2;
        t.block_w = block_w;
        t.block_h = block_h;
        t.blocks = (block_w + block_h) % 2 == 0 ? 4096 : kSlice;
        struct Level {
            u32 width, height, index, layer;
            std::size_t first_block, first_byte;
        };
        std::vector<Level> levels;
        std::size_t num_blocks = 0, size = 0;
        for (u32 layer = 0; layer < t.layers; ++layer) {
            for (u32 i = 0; i < t.levels; ++i) {
                const u32 w = std::max(t.width >> i, 1u), h = std::max(t.height >> i, 1u);
                levels.push_back({w, h, i, layer, num_blocks, size});
                num_blocks += std::size_t{(w + block_w - 1) / block_w} * ((h + block_h - 1) / block_h);
                size += std::size_t{w} * h * 4;
            }
        }
        std::vector<b2::u8> source(num_blocks * 16);
        for (std::size_t i = 0; i < source.size(); i += 16) {
            std::array<b2::u8, 12 * 12 * 4> pixels;
            const auto is_wrong = [&] { return pixels[0] == 255 && pixels[1] == 0 && pixels[2] == 255 && pixels[3] == 255; };
            int tries = i % 7 == 0 ? 1 : 100;  // Few are right in the small sizes
            do {
                for (int k = 0; k < 16; ++k) source[i + k] = static_cast<b2::u8>((seed = seed * 6364136223846793005ull + 1442695040888963407ull) >> 56);
                if (i % 29 == 0) source[i] = 0xFC, source[i + 1] = 0xFD;  // A single color
                b2::gfx::decode_astc_block_2d(&source[i], block_w, block_h, pixels.data());
            } while (--tries > 0 && is_wrong());
        }
        std::memcpy(written + t.blocks, source.data(), source.size());

        auto ici = vk_init<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.format = block_h % 2 == 0 ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
        ici.extent = {t.width, t.height, 1};
        ici.mipLevels = t.levels;
        ici.arrayLayers = t.layers;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        auto formats = vk_init<VkImageFormatListCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO);
        TextureDecoder::allow(ici, formats);
        CHECK(vkCreateImage(vk.device(), &ici, nullptr, &t.image) == VK_SUCCESS);
        VkMemoryRequirements req{};
        vkGetImageMemoryRequirements(vk.device(), t.image, &req);
        const auto place = memory.allocate(vk, req, true);
        vkBindImageMemory(vk.device(), t.image, place.memory, place.offset);

        VkCommandBuffer cmd = vk.begin_immediate();
        decoder.begin(command_buffer++ % TextureDecoder::kCommandBuffers);
        b2::gfx::transition_raw(cmd, t.image, VK_IMAGE_ASPECT_COLOR_BIT, t.levels, t.layers, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
        CHECK(decoder.decode(cmd, t));
        b2::gfx::transition_raw(cmd, t.image, VK_IMAGE_ASPECT_COLOR_BIT, t.levels, t.layers, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        std::vector<VkBufferImageCopy> copies;
        for (const Level& l : levels) copies.push_back({l.first_byte, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, l.index, l.layer, 1}, {0, 0, 0}, {l.width, l.height, 1}});
        vkCmdCopyImageToBuffer(cmd, t.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, down, static_cast<u32>(copies.size()), copies.data());
        vk.end_immediate(cmd);

        std::vector<b2::u8> want(size);
        for (const Level& l : levels) {
            b2::gfx::decode_astc_image_2d(&source[l.first_block * 16], source.size() - l.first_block * 16, l.width, l.height, block_w, block_h, &want[l.first_byte]);
        }
        u32 wrong = 0, errors = 0;
        for (std::size_t i = 0; i < size; i += 4) {
            wrong += std::memcmp(&want[i], read + i, 4) != 0;
            errors += want[i] == 255 && want[i + 1] == 0 && want[i + 2] == 255 && want[i + 3] == 255;
        }
        if (wrong) std::fprintf(stderr, "%ux%u: %u pixels differ\n", block_w, block_h, wrong);
        CHECK(wrong == 0);
        CHECK(errors > 0 && errors < size / 4 / 4);
        decoder.forget_images();
        vkDestroyImage(vk.device(), t.image, nullptr);
        memory.release(vk.device(), place);
    }

    decoder.stop();
    CHECK(!decoder.ready());
    memory.shutdown(vk.device());
    for (const auto& [buffer, bytes] : {std::pair{blocks, blocks_memory}, std::pair{down, down_memory}}) {
        vkDestroyBuffer(vk.device(), buffer, nullptr);
        vkFreeMemory(vk.device(), bytes, nullptr);
    }
}

void test_button_icons() {
    using namespace b2::platform;
    using b2::rt::ButtonSign;
    constexpr b2::u32 kSide = 37, kTimes = 2;
    const auto icon = [&](ButtonSet set, ButtonSign sign) { return b2::gfx::draw_button_icon(set, sign, kSide, kSide, kTimes); };
    const auto all = [](ButtonSet) { return b2::rt::kButtonSigns; };
    for (const ButtonSet set : {ButtonSet::Switch, ButtonSet::Keyboard, ButtonSet::KeyboardInMenu, ButtonSet::PlayStation, ButtonSet::Xbox}) {
        b2::u32 drawn = 0;
        for (b2::u32 i = 0; i < b2::rt::kButtonSigns; ++i) {
            const std::vector<b2::u8> pixels = icon(set, static_cast<ButtonSign>(i));
            if (pixels.empty()) continue;
            ++drawn;
            b2::u32 solid = 0, corners = 0;
            for (std::size_t p = 3; p < pixels.size(); p += 4) solid += pixels[p] == 255;
            for (const std::size_t p : {std::size_t{0}, std::size_t{kSide * kTimes - 1}}) corners += pixels[p * 4 + 3];
            CHECK(pixels.size() == kSide * kTimes * kSide * kTimes * 4 && corners == 0);
            CHECK(solid > pixels.size() / 4 / 10 && solid < pixels.size() / 4);
        }
        // The Switch only needs the tilted stick, and a controller has the sticks of the game
        CHECK(drawn == (set == ButtonSet::Switch ? 2 : set == ButtonSet::Keyboard || set == ButtonSet::KeyboardInMenu ? all(set) : all(set) - 8));
    }
    // The mouse does other things in a menu, but what explains the fight stays
    for (const ButtonSign s : {ButtonSign::A, ButtonSign::B, ButtonSign::X}) CHECK(icon(ButtonSet::Keyboard, s) != icon(ButtonSet::KeyboardInMenu, s));
    for (const ButtonSign s : {ButtonSign::FightA, ButtonSign::FightB, ButtonSign::FightX, ButtonSign::Y}) CHECK(icon(ButtonSet::Keyboard, s) == icon(ButtonSet::KeyboardInMenu, s));
    CHECK(icon(ButtonSet::Keyboard, ButtonSign::A) == icon(ButtonSet::Keyboard, ButtonSign::FightA));
    // Buttons go by their place: the one below is A on an Xbox controller
    CHECK(icon(ButtonSet::Xbox, ButtonSign::B) != icon(ButtonSet::Xbox, ButtonSign::A) && icon(ButtonSet::Xbox, ButtonSign::B) != icon(ButtonSet::PlayStation, ButtonSign::B));
}

void test_larger_pictures(b2::gfx::VkContext& vk) {
    using namespace b2::gfx;
    CHECK(LargerPictures::times_for(16, 16, 4) == 0 && LargerPictures::times_for(17, 8, 4) == 4 && LargerPictures::times_for(512, 1024, 3) == 3);
    CHECK(LargerPictures::times_for(2048, 2048, 4) == 2 && LargerPictures::times_for(4096, 512, 4) == 2 && LargerPictures::times_for(8192, 64, 4) == 0);

    // A white triangle on nothing. It takes two parts, side by side. In a corner is a color without anything to see, like the shadow
    // that the letters of the game have there.
    constexpr b2::u32 kWidth = 160, kHeight = 64, kTimes = 3;
    std::vector<b2::u8> pixels(kWidth * kHeight * 4);
    const auto inside = [](b2::u32 x, b2::u32 y) { return x < 140 && 2 * y > x / 2; };
    for (b2::u32 y = 0; y < kHeight; ++y) {
        for (b2::u32 x = 0; x < kWidth; ++x) {
            std::memset(&pixels[(y * kWidth + x) * 4], inside(x, y) ? 255 : 0, 4);
            if (x >= 150 && y < 10) pixels[(y * kWidth + x) * 4] = 80;
        }
    }
    ImageMemory memory;
    std::vector<VkImage> images;
    std::vector<ImageMemory::Allocation> allocations;
    std::vector<VkImageView> views;
    VkBuffer up = VK_NULL_HANDLE, down = VK_NULL_HANDLE;
    VkDeviceMemory up_memory = VK_NULL_HANDLE, down_memory = VK_NULL_HANDLE;
    std::memcpy(new_buffer(vk, pixels.size(), VK_BUFFER_USAGE_TRANSFER_SRC_BIT, up, up_memory), pixels.data(), pixels.size());
    const auto new_image = [&](b2::u32 width, b2::u32 height, VkImageUsageFlags usage) {
        auto ici = vk_init<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.format = VK_FORMAT_R8G8B8A8_UNORM;
        ici.extent = {width, height, 1};
        ici.mipLevels = ici.arrayLayers = 1;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.usage = usage;
        vkCreateImage(vk.device(), &ici, nullptr, &images.emplace_back());
        VkMemoryRequirements req{};
        vkGetImageMemoryRequirements(vk.device(), images.back(), &req);
        allocations.push_back(memory.allocate(vk, req, true));
        vkBindImageMemory(vk.device(), images.back(), allocations.back().memory, allocations.back().offset);
        auto vci = vk_init<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
        vci.image = images.back();
        vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vci.format = VK_FORMAT_R8G8B8A8_UNORM;
        vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCreateImageView(vk.device(), &vci, nullptr, &views.emplace_back());
        return images.back();
    };
    VkCommandBuffer cmd = vk.begin_immediate();
    for (int i = 0; i < 2; ++i) {
        const VkImage image = new_image(kWidth, kHeight, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        transition_raw(cmd, image, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkBufferImageCopy copy{};
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {kWidth, kHeight, 1};
        vkCmdCopyBufferToImage(cmd, up, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
        transition_raw(cmd, image, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }
    vk.end_immediate(cmd);

    // Room for one of them only. The other has to wait until that one is not drawn any more.
    LargerPictures larger;
    std::vector<VkImage> shown(4, VK_NULL_HANDLE);
    CHECK(larger.start(vk, memory, kTimes, 700u << 10, 4, [&](b2::u32 place, VkImage image, VkImageView) { shown[place] = image; }));
    b2::u64 submission = 1;
    const auto draw = [&](b2::u64 id, int times) {
        b2::u32 place = LargerPictures::kNone;
        for (int i = 0; i < times; ++i, ++submission) {
            place = larger.find(id, {views[id], kWidth, kHeight}, submission);
            larger.work({submission - 1, submission + 1});
            vk.wait_idle();
        }
        return place;
    };
    larger.changed(0, pixels, submission);
    CHECK(draw(0, 1) == LargerPictures::kNone);  // Its pixels are not there yet
    const b2::u32 place = draw(0, 6);
    CHECK(place < shown.size() && shown[place < shown.size() ? place : 0] != VK_NULL_HANDLE && larger.memory_used() > 0);
    CHECK(draw(1, 20) != place && larger.memory_used() <= 700u << 10);
    larger.changed(0, pixels, submission);  // The same again
    CHECK(draw(0, 1) == place);

    if (place < shown.size() && shown[place]) {
        constexpr b2::u32 w = kWidth * kTimes, h = kHeight * kTimes;
        b2::u8* seen = new_buffer(vk, w * h * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, down, down_memory);
        cmd = vk.begin_immediate();
        transition_raw(cmd, shown[place], VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        VkBufferImageCopy copy{};
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {w, h, 1};
        vkCmdCopyImageToBuffer(cmd, shown[place], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, down, 1, &copy);
        transition_raw(cmd, shown[place], VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        vk.end_immediate(cmd);
        b2::u32 wrong = 0, between = 0;
        for (b2::u32 y = 0; y < h; ++y) {
            for (b2::u32 x = 0; x < w; ++x) {
                const b2::u32 sx = x / kTimes, sy = y / kTimes, alpha = seen[(y * w + x) * 4 + 3];
                bool same = true;  // What is around it in the small picture
                for (b2::u32 j = sy > 1 ? sy - 2 : 0; j < std::min(sy + 3, kHeight); ++j) {
                    for (b2::u32 i = sx > 1 ? sx - 2 : 0; i < std::min(sx + 3, kWidth); ++i) same &= inside(i, j) == inside(sx, sy);
                }
                if (same && alpha != (inside(sx, sy) ? 255u : 0u)) ++wrong;
                if (alpha > 0 && alpha < 255) ++between;
                if (alpha > 0 && seen[(y * w + x) * 4] < 254) ++wrong;  // Still white where it starts to be transparent
            }
        }
        CHECK(wrong == 0);
        const b2::u8* shadow = seen + ((4 * kTimes) * w + 155 * kTimes) * 4;
        CHECK(shadow[0] == 80 && shadow[1] == 0 && shadow[2] == 0 && shadow[3] == 0);
        CHECK(between > 0 && between < w * h / 20);  // The contour is narrow
    }

    // A version of the same picture with something over it, and with a part of it in another place
    {
        constexpr b2::u32 w = kWidth * kTimes, h = kHeight * kTimes;
        constexpr VkImageSubresourceLayers kLevel{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        VkBuffer drawings = VK_NULL_HANDLE, copied = VK_NULL_HANDLE;
        VkDeviceMemory drawings_memory = VK_NULL_HANDLE, copied_memory = VK_NULL_HANDLE;
        std::memset(new_buffer(vk, 30 * 30 * 4, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, drawings, drawings_memory), 0x55, 30 * 30 * 4);
        const LargerPictures::Overlay overlay{drawings, {{0, 0, 0, kLevel, {420, 0, 0}, {30, 30, 1}}}, {{kLevel, {0, 90, 0}, kLevel, {420, 60, 0}, {30, 30, 1}}}, kTimes};
        b2::u32 version = LargerPictures::kNone;
        for (int i = 0; i < 200 && version == LargerPictures::kNone; ++i, ++submission) {
            version = larger.find(0, 1, {views[0], kWidth, kHeight}, overlay, submission);
            larger.work({submission - 1, submission + 1});
            vk.wait_idle();
        }
        CHECK(version < shown.size() && version != place);
        if (version < shown.size()) {
            const b2::u8* seen = new_buffer(vk, w * h * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, copied, copied_memory);
            cmd = vk.begin_immediate();
            transition_raw(cmd, shown[version], VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            const VkBufferImageCopy copy{0, 0, 0, kLevel, {0, 0, 0}, {w, h, 1}};
            vkCmdCopyImageToBuffer(cmd, shown[version], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, copied, 1, &copy);
            transition_raw(cmd, shown[version], VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            vk.end_immediate(cmd);
            const auto at = [&](b2::u32 x, b2::u32 y) { return seen[(y * w + x) * 4 + 3]; };
            CHECK(at(420, 0) == 0x55 && at(449, 29) == 0x55 && at(451, 31) == 0);
            CHECK(at(435, 75) == 255 && at(435, 100) == 0 && at(15, 105) == 255);
            // It keeps its memory, also when another picture needs some
            draw(1, 200);
            CHECK(larger.find(0, 1, {views[0], kWidth, kHeight}, overlay, submission) == version);
            vk.wait_idle();
        }
        larger.forget(0);
        vkDestroyBuffer(vk.device(), drawings, nullptr);
        vkDestroyBuffer(vk.device(), copied, nullptr);
        vkFreeMemory(vk.device(), drawings_memory, nullptr);
        vkFreeMemory(vk.device(), copied_memory, nullptr);
    }

    draw(1, 200);
    CHECK(draw(1, 1) != LargerPictures::kNone && draw(0, 1) == LargerPictures::kNone);  // Now there is room for this one
    pixels[3] ^= 1;
    larger.changed(1, pixels, submission);
    CHECK(draw(1, 1) == LargerPictures::kNone);
    vk.wait_idle();
    larger.forget(0);
    larger.forget(1);
    larger.stop();
    CHECK(larger.memory_used() == 0 && larger.find(0, {views[0], kWidth, kHeight}, 1) == LargerPictures::kNone);

    // A graphics card that does not tell how long its work took
    const auto real_create = vkCreateQueryPool;
    vkCreateQueryPool = [](VkDevice, const VkQueryPoolCreateInfo*, const VkAllocationCallbacks*, VkQueryPool*) { return VK_ERROR_OUT_OF_HOST_MEMORY; };
    CHECK(larger.start(vk, memory, kTimes, 700u << 10, 4, [&](b2::u32 at, VkImage image, VkImageView) { shown[at] = image; }));
    vkCreateQueryPool = real_create;
    for (int i = 0; i < 8; ++i) {
        pixels[3] ^= 1;
        larger.changed(0, pixels, submission);
        CHECK(draw(0, 100) != LargerPictures::kNone);
    }
    larger.stop();
    for (VkImageView v : views) vkDestroyImageView(vk.device(), v, nullptr);
    for (std::size_t i = 0; i < images.size(); ++i) {
        vkDestroyImage(vk.device(), images[i], nullptr);
        memory.release(vk.device(), allocations[i]);
    }
    for (VkBuffer b : {up, down}) vkDestroyBuffer(vk.device(), b, nullptr);
    for (VkDeviceMemory m : {up_memory, down_memory}) vkFreeMemory(vk.device(), m, nullptr);
    memory.shutdown(vk.device());
}

void test_maxwell_shader_compiler(b2::gfx::VkContext& vk) {
    // 1. Synthetic minimal Maxwell Vertex Shader (clean-room unit test):
    //    ALD R0..R3 from attr 0 (0x80..0x8C), AST R0..R3 to gl_Position (0x70..0x7C), EXIT
    std::vector<b2::u8> ctrl(0x720, 0);
    std::vector<b2::u8> gpu(0x200, 0);
    auto wr32 = [](std::vector<b2::u8>& buf, std::size_t off, b2::u32 v) { std::memcpy(buf.data() + off, &v, 4); };
    auto wr64 = [](std::vector<b2::u8>& buf, std::size_t off, b2::u64 v) { std::memcpy(buf.data() + off, &v, 8); };
    wr32(ctrl, 0x000, 0x98761234u);
    wr32(ctrl, 0x6F8, 0x80u);  // code_size
    wr32(ctrl, 0x700, 0x180u); // c1_off
    wr32(ctrl, 0x704, 0x180u); // c1_end
    wr32(ctrl, 0x708, 0x30u);  // sph_off
    wr32(ctrl, 0x70C, 8u);     // num_regs
    wr32(gpu, 0x30, (1u << 10));  // SPH stage = Vertex (1)
    // Bundle 0 at 0x80: sched, ALD R0..R3 (attr 0), AST R0..R3 to 0x70, AST R0 to 0x6C (PointSize)
    // Bundle 1 at 0xA0: sched, XMAD R4, R1, 0x30, RZ; RRO R5, R0; EXIT
    wr32(ctrl, 0x6F8, 0x60u);  // code_size
    wr64(gpu, 0x80, 0x0000000000000000ULL);
    wr64(gpu, 0x88, 0xEFD980000807FF00ULL);  // ALD.128 R0, a[0x80]
    wr64(gpu, 0x90, 0xEFF180000707FF00ULL);  // AST.128 a[0x70], R0
    wr64(gpu, 0x98, 0xEFF0000006C7FF00ULL);  // AST.32  a[0x6C], R0 (PointSize)
    wr64(gpu, 0xA0, 0x0000000000000000ULL);
    wr64(gpu, 0xA8, 0x36007F8003070104ULL);  // XMAD R4, R1, 0x30, RZ
    wr64(gpu, 0xB0, 0x5C90000000070005ULL);  // RRO.SINCOS R5, R0
    wr64(gpu, 0xB8, 0xE30000000007000FULL);  // EXIT

    b2::gfx::CompiledShader cs;
    std::string err;
    const bool ok = b2::gfx::compile_maxwell_to_spirv(ctrl.data(), ctrl.size(), gpu.data(), gpu.size(), cs, err, 0u, 0u);
    if (!ok) std::fprintf(stderr, "Synthetic VS compile failed: %s\n", err.c_str());
    CHECK(ok);
    CHECK(cs.stage == b2::gfx::MaxwellStage::Vertex);
    CHECK(cs.num_unsupported == 0);
    CHECK(!cs.spirv.empty());

    auto smci = b2::gfx::vk_init<VkShaderModuleCreateInfo>(VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
    smci.codeSize = cs.spirv.size() * sizeof(b2::u32);
    smci.pCode = cs.spirv.data();
    VkShaderModule mod = VK_NULL_HANDLE;
    const VkResult res = vkCreateShaderModule(vk.device(), &smci, nullptr, &mod);
    CHECK(res == VK_SUCCESS);
    if (mod != VK_NULL_HANDLE) vkDestroyShaderModule(vk.device(), mod, nullptr);

    // Also validate typed UINT vertex attribute variant (uvec4 at location 0)
    b2::gfx::CompiledShader cs_u;
    CHECK(b2::gfx::compile_maxwell_to_spirv(ctrl.data(), ctrl.size(), gpu.data(), gpu.size(), cs_u, err, 1u, 0u));
    CHECK(cs_u.num_unsupported == 0);
    smci.codeSize = cs_u.spirv.size() * sizeof(b2::u32);
    smci.pCode = cs_u.spirv.data();
    mod = VK_NULL_HANDLE;
    CHECK(vkCreateShaderModule(vk.device(), &smci, nullptr, &mod) == VK_SUCCESS);
    if (mod != VK_NULL_HANDLE) vkDestroyShaderModule(vk.device(), mod, nullptr);

    // An output that only the next stage knows about
    b2::gfx::CompiledShader cs_extra;
    CHECK(b2::gfx::compile_maxwell_to_spirv(ctrl.data(), ctrl.size(), gpu.data(), gpu.size(), cs_extra, err, 0u, 0u, 0xFFu, 1u << 9));
    CHECK(cs.output_attr_mask == 0u && cs_extra.output_attr_mask == 1u << 9);
    smci.codeSize = cs_extra.spirv.size() * sizeof(b2::u32);
    smci.pCode = cs_extra.spirv.data();
    mod = VK_NULL_HANDLE;
    CHECK(vkCreateShaderModule(vk.device(), &smci, nullptr, &mod) == VK_SUCCESS);
    if (mod != VK_NULL_HANDLE) vkDestroyShaderModule(vk.device(), mod, nullptr);

    // 2. Verify NVN 53.x BPTC/BC7/BC6H format enum table (77=BC7_UNORM, 78=BC7_SRGB, 79=BC6H_SFLOAT, 80=BC6H_UFLOAT)
    CHECK(b2::gfx::nvn_format_info(77).vk_format == VK_FORMAT_BC7_UNORM_BLOCK);
    CHECK(b2::gfx::nvn_format_info(78).vk_format == VK_FORMAT_BC7_SRGB_BLOCK);
    CHECK(b2::gfx::nvn_format_info(79).vk_format == VK_FORMAT_BC6H_SFLOAT_BLOCK);
    CHECK(b2::gfx::nvn_format_info(80).vk_format == VK_FORMAT_BC6H_UFLOAT_BLOCK);

    // 3. Synthetic Maxwell Fragment Shader testing FSET (reg 0x5896 + cbuf 0x48f3 + cbuf 0x48b1),
    //    IMNMX.S32 (0x5c21), and depth-only fs_rt_mask=0 output suppression
    {
        std::vector<b2::u8> fctrl(0x720, 0);
        std::vector<b2::u8> fgpu(0x200, 0);
        wr32(fctrl, 0x000, 0x98761234u);
        wr32(fctrl, 0x6F8, 0x60u);
        wr32(fctrl, 0x700, 0x180u);
        wr32(fctrl, 0x704, 0x180u);
        wr32(fctrl, 0x708, 0x30u);
        wr32(fctrl, 0x70C, 32u);
        wr32(fgpu, 0x30, (5u << 10));  // SPH stage = Fragment (5)
        wr32(fgpu, 0x30 + 18 * 4, 0xFu);  // RT0 RGBA
        wr64(fgpu, 0x80, 0ULL);
        wr64(fgpu, 0x88, 0x48F30BB400370C15ULL);  // FSET.FTZ.BF.LE.AND R21, -|R12|, -c[13][0x0C], PT
        wr64(fgpu, 0x90, 0x5896038001171711ULL);  // FSET.FTZ.BF.GE.AND R17, R23, R17, PT
        wr64(fgpu, 0x98, 0x48B1039C0447FF14ULL);  // FSET.FTZ.BF.LT.AND R20, RZ, -c[7][0x110], PT
        wr64(fgpu, 0xA0, 0ULL);
        wr64(fgpu, 0xA8, 0x5C21078001270404ULL);  // IMNMX.S32 R4, R4, R18, !PT
        wr64(fgpu, 0xB0, 0xE30000000007000FULL);  // EXIT
        wr64(fgpu, 0xB8, 0x50B0000000070F00ULL);  // NOP

        b2::gfx::CompiledShader fcs;
        std::string ferr;
        CHECK(b2::gfx::compile_maxwell_to_spirv(fctrl.data(), fctrl.size(), fgpu.data(), fgpu.size(), fcs, ferr, 0u, 0u, 0x1u));
        CHECK(fcs.num_unsupported == 0);
        CHECK(fcs.output_attr_mask == 1u);
        smci.codeSize = fcs.spirv.size() * sizeof(b2::u32);
        smci.pCode = fcs.spirv.data();
        mod = VK_NULL_HANDLE;
        CHECK(vkCreateShaderModule(vk.device(), &smci, nullptr, &mod) == VK_SUCCESS);
        if (mod != VK_NULL_HANDLE) vkDestroyShaderModule(vk.device(), mod, nullptr);

        // Depth-only pass variant (fs_rt_mask = 0): zero color outputs!
        b2::gfx::CompiledShader fcs_z;
        CHECK(b2::gfx::compile_maxwell_to_spirv(fctrl.data(), fctrl.size(), fgpu.data(), fgpu.size(), fcs_z, ferr, 0u, 0u, 0u));
        CHECK(fcs_z.num_unsupported == 0);
        CHECK(fcs_z.output_attr_mask == 0u);
        smci.codeSize = fcs_z.spirv.size() * sizeof(b2::u32);
        smci.pCode = fcs_z.spirv.data();
        mod = VK_NULL_HANDLE;
        CHECK(vkCreateShaderModule(vk.device(), &smci, nullptr, &mod) == VK_SUCCESS);
        if (mod != VK_NULL_HANDLE) vkDestroyShaderModule(vk.device(), mod, nullptr);
    }
}

// ---- Maxwell control flow, executed on the GPU ----

// Hand-assembled SM_50 instructions (predicate 7 = PT, 8 = !P0).
constexpr b2::u32 kFloatOne = 0x3F800000u;
constexpr b2::u64 kExit = 0xE30000000007000FULL;
constexpr b2::u64 sass_output(b2::u32 place, b2::u32 ra) { return 0xEFF180000007FF00ULL | (b2::u64(place) << 20) | ra; }  // Four registers
constexpr b2::u64 sass_mov32i(b2::u32 rd, b2::u32 imm) { return 0x010000000007F000ULL | (b2::u64(imm) << 20) | rd; }
constexpr b2::u64 sass_isetp_ne_zero(b2::u32 ra) { return 0x5B6A03800FF70007ULL | (b2::u64(ra) << 8); }  // P0 = (ra != 0)
constexpr b2::u64 sass_sync(b2::u32 pred = 7) { return 0xF0F800000000000FULL | (b2::u64(pred) << 16); }
// Each 32-byte bundle holds a scheduling word followed by three instructions.
constexpr b2::u32 sass_offset(b2::u32 index) { return (index / 3u) * 32u + 8u + (index % 3u) * 8u; }
constexpr b2::u64 sass_rel(b2::u32 from, b2::u32 to) { return b2::u64((sass_offset(to) - sass_offset(from) - 8u) & 0xFFFFFFu) << 20; }
constexpr b2::u64 sass_ssy(b2::u32 at, b2::u32 to) { return 0xE290000000000000ULL | sass_rel(at, to); }
constexpr b2::u64 sass_bra(b2::u32 at, b2::u32 to, b2::u32 pred) { return 0xE24000000000000FULL | sass_rel(at, to) | (b2::u64(pred) << 16); }

// `table` holds the constants that come with the shader, in bank 1.
bool compile_sass(b2::u32 stage, const std::vector<b2::u64>& code, b2::gfx::CompiledShader& out, const std::vector<b2::u32>& table = {}, bool sharper_textures = false,
                  bool clean_shadows = false, bool more_light = false, bool scene_light = false, bool ambient_occlusion = false) {
    std::vector<b2::u8> ctrl(0x720, 0);
    std::vector<b2::u8> gpu(0x1000, 0);
    auto wr32 = [](std::vector<b2::u8>& buf, std::size_t off, b2::u32 v) { std::memcpy(buf.data() + off, &v, 4); };
    wr32(ctrl, 0x000, 0x98761234u);
    wr32(ctrl, 0x6F8, (static_cast<b2::u32>(code.size() + 2u) / 3u) * 32u);  // code_size
    wr32(ctrl, 0x700, 0x800u);                                               // c1_off and c1_end
    wr32(ctrl, 0x704, 0x800u + static_cast<b2::u32>(table.size() * 4));
    if (!table.empty()) std::memcpy(gpu.data() + 0x800, table.data(), table.size() * 4);
    wr32(ctrl, 0x708, 0x30u);  // sph_off
    wr32(ctrl, 0x70C, 32u);    // num_regs
    wr32(gpu, 0x30, stage << 10);
    wr32(gpu, 0x30 + 18 * 4, 0xFu);  // RT0 RGBA comes from R0..R3
    if (stage == 5u) {  // Inputs 1, 6 and 7, with perspective
        wr32(gpu, 0x30 + 6 * 4, 0xAA00u);
        wr32(gpu, 0x30 + 7 * 4, 0xAAAA0000u);
    }
    for (b2::u32 i = 0; i < code.size(); ++i) std::memcpy(gpu.data() + 0x80 + sass_offset(i), &code[i], 8);
    std::string err;
    return b2::gfx::compile_maxwell_to_spirv(ctrl.data(), ctrl.size(), gpu.data(), gpu.size(), out, err, 0u, 0u, 0x1u, 0u, sharper_textures, clean_shadows, more_light,
                                             scene_light, ambient_occlusion);
}

// A square texture that repeats, for a shader that reads it with this handle
struct TestTexture {
    b2::u32 side = 0;
    std::vector<b2::u8> pixels;  // RGBA8, or RGBA32F with `scene_light`
    b2::u32 handle = 0;
    bool sharper = false, clean_shadows = false;  // See compile_maxwell_to_spirv
    float bank13[4]{};                            // And the code that draws the triangle
    std::vector<b2::u64> vertex_code{};
    bool scene_light = false;
    float fog[3]{};            // In bank 9
    bool ambient_occlusion = false, has_shade = false;  // `pixels` are of the picture of AmbientOcclusion
};

// What the game has in its sets of descriptors, with only one texture and one sampler
struct TestBindings {
    VkDescriptorSetLayout layouts[3]{};
    VkDescriptorSet sets[2]{};  // 1 and 2
    VkDescriptorPool pool = VK_NULL_HANDLE;
    VkImage image = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkSampler sampler = VK_NULL_HANDLE;
    VkBuffer constants = VK_NULL_HANDLE;
    VkDeviceMemory image_memory = VK_NULL_HANDLE, constants_memory = VK_NULL_HANDLE;
};

TestBindings bind_texture(b2::gfx::VkContext& vk, const TestTexture& texture) {
    using namespace b2::gfx;
    VkDevice dev = vk.device();
    TestBindings b;
    auto ici = vk_init<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = texture.scene_light || texture.ambient_occlusion ? VK_FORMAT_R32G32B32A32_SFLOAT : VK_FORMAT_R8G8B8A8_UNORM;
    ici.extent = {texture.side, texture.side, 1};
    ici.mipLevels = ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    CHECK(vkCreateImage(dev, &ici, nullptr, &b.image) == VK_SUCCESS);
    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(dev, b.image, &req);
    auto mai = vk_init<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = vk.find_memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    CHECK(vkAllocateMemory(dev, &mai, nullptr, &b.image_memory) == VK_SUCCESS);
    vkBindImageMemory(dev, b.image, b.image_memory, 0);
    auto ivci = vk_init<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
    ivci.image = b.image;
    ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    ivci.format = ici.format;
    ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    CHECK(vkCreateImageView(dev, &ivci, nullptr, &b.view) == VK_SUCCESS);
    auto sci = vk_init<VkSamplerCreateInfo>(VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO);
    sci.magFilter = sci.minFilter = VK_FILTER_LINEAR;
    CHECK(vkCreateSampler(dev, &sci, nullptr, &b.sampler) == VK_SUCCESS);

    VkBuffer up = VK_NULL_HANDLE;
    VkDeviceMemory up_memory = VK_NULL_HANDLE;
    std::memcpy(new_buffer(vk, texture.pixels.size(), VK_BUFFER_USAGE_TRANSFER_SRC_BIT, up, up_memory), texture.pixels.data(), texture.pixels.size());
    VkCommandBuffer cmd = vk.begin_immediate();
    const auto change = [&](VkImageLayout from, VkImageLayout to) {
        auto barrier = vk_init<VkImageMemoryBarrier2>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2);
        barrier.srcStageMask = barrier.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        barrier.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
        barrier.oldLayout = from;
        barrier.newLayout = to;
        barrier.image = b.image;
        barrier.subresourceRange = ivci.subresourceRange;
        auto dep = vk_init<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
        dep.imageMemoryBarrierCount = 1;
        dep.pImageMemoryBarriers = &barrier;
        vkCmdPipelineBarrier2(cmd, &dep);
    };
    change(VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = ici.extent;
    vkCmdCopyBufferToImage(cmd, up, b.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    change(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    vk.end_immediate(cmd);
    vkDestroyBuffer(dev, up, nullptr);
    vkFreeMemory(dev, up_memory, nullptr);

    constexpr VkDeviceSize kBank = 65536;
    auto* words = reinterpret_cast<b2::u32*>(new_buffer(vk, kBank, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, b.constants, b.constants_memory));
    std::memset(words, 0, kBank);
    std::memcpy(words, texture.bank13, sizeof(texture.bank13));  // All banks are the same, the handles come after this
    std::memcpy(words + 4, texture.fog, sizeof(texture.fog));
    if (texture.has_shade) {
        words[kShadeWord] = texture.handle;
        words[kShadePartWord] = std::bit_cast<b2::u32>(0.5f);
    }
    for (b2::u32 slot = 0; slot < 32; ++slot) words[8 + 2 * slot] = texture.handle;

    const VkDescriptorSetLayoutBinding banks[] = {{2, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
                                                  {9, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
                                                  {13, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr}};
    const VkDescriptorSetLayoutBinding arrays[] = {{0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kMaxBindlessTextures, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
                                                   {1, VK_DESCRIPTOR_TYPE_SAMPLER, kMaxBindlessSamplers, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr}};
    constexpr VkDescriptorBindingFlags kSome = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT;
    const VkDescriptorBindingFlags some[] = {kSome, kSome};
    auto flags = vk_init<VkDescriptorSetLayoutBindingFlagsCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO);
    flags.bindingCount = 2;
    flags.pBindingFlags = some;
    for (b2::u32 i = 0; i < 3; ++i) {
        auto ci = vk_init<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
        ci.pNext = i == 2 ? &flags : nullptr;
        ci.flags = i == 2 ? VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT : 0;
        ci.bindingCount = i == 0 ? 0 : i == 1 ? 3 : 2;
        ci.pBindings = i == 2 ? arrays : banks;
        CHECK(vkCreateDescriptorSetLayout(dev, &ci, nullptr, &b.layouts[i]) == VK_SUCCESS);
    }
    const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 3}, {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kMaxBindlessTextures}, {VK_DESCRIPTOR_TYPE_SAMPLER, kMaxBindlessSamplers}};
    auto dpci = vk_init<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
    dpci.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
    dpci.maxSets = 2;
    dpci.poolSizeCount = 3;
    dpci.pPoolSizes = sizes;
    CHECK(vkCreateDescriptorPool(dev, &dpci, nullptr, &b.pool) == VK_SUCCESS);
    auto dsai = vk_init<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
    dsai.descriptorPool = b.pool;
    dsai.descriptorSetCount = 2;
    dsai.pSetLayouts = b.layouts + 1;
    CHECK(vkAllocateDescriptorSets(dev, &dsai, b.sets) == VK_SUCCESS);
    const VkDescriptorBufferInfo bank_info{b.constants, 0, kBank};
    const VkDescriptorImageInfo image_info{VK_NULL_HANDLE, b.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}, sampler_info{b.sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
    VkWriteDescriptorSet writes[5]{};
    for (auto& w : writes) {
        w = vk_init<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
        w.dstSet = b.sets[1];
        w.descriptorCount = 1;
    }
    writes[0].dstSet = b.sets[0];
    writes[0].dstBinding = 2;
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    writes[0].pBufferInfo = &bank_info;
    writes[1].dstArrayElement = texture.handle & (kMaxBindlessTextures - 1u);
    writes[1].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    writes[1].pImageInfo = &image_info;
    writes[2].dstBinding = 1;
    writes[2].dstArrayElement = texture.handle >> 20;
    writes[2].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
    writes[2].pImageInfo = &sampler_info;
    writes[3] = writes[4] = writes[0];
    writes[3].dstBinding = 13;
    writes[4].dstBinding = 9;
    vkUpdateDescriptorSets(dev, 5, writes, 0, nullptr);
    return b;
}

void unbind_texture(VkDevice dev, const TestBindings& b) {
    vkDestroyDescriptorPool(dev, b.pool, nullptr);
    for (VkDescriptorSetLayout layout : b.layouts) vkDestroyDescriptorSetLayout(dev, layout, nullptr);
    vkDestroySampler(dev, b.sampler, nullptr);
    vkDestroyImageView(dev, b.view, nullptr);
    vkDestroyImage(dev, b.image, nullptr);
    vkFreeMemory(dev, b.image_memory, nullptr);
    vkDestroyBuffer(dev, b.constants, nullptr);
    vkFreeMemory(dev, b.constants_memory, nullptr);
}

// Draw one full-screen triangle with the given fragment shader and return the RGBA8 value of a pixel.
b2::u32 render_fragment_sass(b2::gfx::VkContext& vk, const std::vector<b2::u64>& fs_code, b2::u32 num_unsupported = 0,
                             const std::vector<b2::u32>& table = {}, b2::u32 x = 1, b2::u32 y = 1, b2::u32 flags = 0,
                             const TestTexture* texture = nullptr, const std::array<float, 2>* light = nullptr) {
    using b2::gfx::vk_init;
    VkDevice dev = vk.device();
    b2::gfx::CompiledShader cs[2];
    // ALD.128 R0, a[0x80]; AST.128 a[0x70], R0; EXIT
    std::vector<b2::u64> vs_code = {0xEFD980000807FF00ULL, sass_output(0x70, 0)};
    if (texture) vs_code.insert(vs_code.end(), texture->vertex_code.begin(), texture->vertex_code.end());
    vs_code.push_back(kExit);
    CHECK(compile_sass(1u, vs_code, cs[0]));
    CHECK(compile_sass(5u, fs_code, cs[1], table, texture && texture->sharper, texture && texture->clean_shadows, light != nullptr,
                       texture && texture->scene_light, texture && texture->ambient_occlusion));
    CHECK(cs[1].num_unsupported == num_unsupported);

    VkPipelineShaderStageCreateInfo stages[2]{};
    for (int i = 0; i < 2; ++i) {
        auto smci = vk_init<VkShaderModuleCreateInfo>(VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
        smci.codeSize = cs[i].spirv.size() * sizeof(b2::u32);
        smci.pCode = cs[i].spirv.data();
        stages[i] = vk_init<VkPipelineShaderStageCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO);
        stages[i].stage = (i == 0) ? VK_SHADER_STAGE_VERTEX_BIT : VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[i].pName = "main";
        CHECK(vkCreateShaderModule(dev, &smci, nullptr, &stages[i].module) == VK_SUCCESS);
    }

    // 4x4 render target, and one host-visible buffer: vertices at 0, pixel readback at 256
    constexpr VkFormat kFmt = VK_FORMAT_R8G8B8A8_UNORM;
    constexpr VkExtent3D kExtent{4, 4, 1};
    constexpr VkDeviceSize kReadbackOff = 256;
    auto ici = vk_init<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = kFmt;
    ici.extent = kExtent;
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    VkImage img = VK_NULL_HANDLE;
    vkCreateImage(dev, &ici, nullptr, &img);
    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(dev, img, &req);
    auto mai = vk_init<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = vk.find_memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkDeviceMemory img_mem = VK_NULL_HANDLE;
    vkAllocateMemory(dev, &mai, nullptr, &img_mem);
    vkBindImageMemory(dev, img, img_mem, 0);
    auto ivci = vk_init<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
    ivci.image = img;
    ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    ivci.format = kFmt;
    ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageView view = VK_NULL_HANDLE;
    vkCreateImageView(dev, &ivci, nullptr, &view);

    auto bci = vk_init<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
    bci.size = 4096;
    bci.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VkBuffer buf = VK_NULL_HANDLE;
    vkCreateBuffer(dev, &bci, nullptr, &buf);
    vkGetBufferMemoryRequirements(dev, buf, &req);
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = vk.find_memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VkDeviceMemory buf_mem = VK_NULL_HANDLE;
    vkAllocateMemory(dev, &mai, nullptr, &buf_mem);
    vkBindBufferMemory(dev, buf, buf_mem, 0);
    b2::u8* mapped = nullptr;
    vkMapMemory(dev, buf_mem, 0, VK_WHOLE_SIZE, 0, reinterpret_cast<void**>(&mapped));
    const float verts[12] = {-1.f, -1.f, 0.5f, 1.f, 3.f, -1.f, 0.5f, 1.f, -1.f, 3.f, 0.5f, 1.f};
    std::memcpy(mapped, verts, sizeof(verts));

    const VkPushConstantRange pcr{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(b2::gfx::PushValues)};
    auto plci = vk_init<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
    plci.pushConstantRangeCount = 1;
    plci.pPushConstantRanges = &pcr;
    TestBindings bindings;
    if (texture) {
        bindings = bind_texture(vk, *texture);
        plci.setLayoutCount = 3;
        plci.pSetLayouts = bindings.layouts;
    }
    VkPipelineLayout layout = VK_NULL_HANDLE;
    vkCreatePipelineLayout(dev, &plci, nullptr, &layout);

    const VkVertexInputBindingDescription vbind{0, 16, VK_VERTEX_INPUT_RATE_VERTEX};
    const VkVertexInputAttributeDescription vattr{0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0};
    auto vis = vk_init<VkPipelineVertexInputStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO);
    vis.vertexBindingDescriptionCount = 1;
    vis.pVertexBindingDescriptions = &vbind;
    vis.vertexAttributeDescriptionCount = 1;
    vis.pVertexAttributeDescriptions = &vattr;
    auto ias = vk_init<VkPipelineInputAssemblyStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO);
    ias.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    const VkViewport vp{0.f, 0.f, 4.f, 4.f, 0.f, 1.f};
    const VkRect2D area{{0, 0}, {4, 4}};
    auto vps = vk_init<VkPipelineViewportStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO);
    vps.viewportCount = 1;
    vps.pViewports = &vp;
    vps.scissorCount = 1;
    vps.pScissors = &area;
    auto ras = vk_init<VkPipelineRasterizationStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO);
    ras.lineWidth = 1.0f;
    auto mss = vk_init<VkPipelineMultisampleStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO);
    mss.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState cba{};
    cba.colorWriteMask = 0xFu;
    auto cbs = vk_init<VkPipelineColorBlendStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO);
    cbs.attachmentCount = 1;
    cbs.pAttachments = &cba;
    auto prci = vk_init<VkPipelineRenderingCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO);
    prci.colorAttachmentCount = 1;
    prci.pColorAttachmentFormats = &kFmt;
    auto gpci = vk_init<VkGraphicsPipelineCreateInfo>(VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);
    gpci.pNext = &prci;
    gpci.stageCount = 2;
    gpci.pStages = stages;
    gpci.pVertexInputState = &vis;
    gpci.pInputAssemblyState = &ias;
    gpci.pViewportState = &vps;
    gpci.pRasterizationState = &ras;
    gpci.pMultisampleState = &mss;
    gpci.pColorBlendState = &cbs;
    gpci.layout = layout;
    VkPipeline pipe = VK_NULL_HANDLE;
    CHECK(vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gpci, nullptr, &pipe) == VK_SUCCESS);

    VkCommandBuffer cmd = vk.begin_immediate();
    auto barrier = [&](VkImageLayout from, VkImageLayout to) {
        auto b = vk_init<VkImageMemoryBarrier2>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2);
        b.srcStageMask = b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        b.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
        b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
        b.oldLayout = from;
        b.newLayout = to;
        b.image = img;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        auto dep = vk_init<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
        dep.imageMemoryBarrierCount = 1;
        dep.pImageMemoryBarriers = &b;
        vkCmdPipelineBarrier2(cmd, &dep);
    };
    barrier(VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    auto att = vk_init<VkRenderingAttachmentInfo>(VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO);
    att.imageView = view;
    att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    auto ri = vk_init<VkRenderingInfo>(VK_STRUCTURE_TYPE_RENDERING_INFO);
    ri.renderArea = area;
    ri.layerCount = 1;
    ri.colorAttachmentCount = 1;
    ri.pColorAttachments = &att;
    vkCmdBeginRendering(cmd, &ri);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    const b2::gfx::PushValues pc{1.0f, 0.0f, 8u, flags, light ? (*light)[0] : 0.0f, light ? (*light)[1] : 0.0f};
    vkCmdPushConstants(cmd, layout, pcr.stageFlags, 0, sizeof(pc), &pc);
    if (texture) vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 1, 2, bindings.sets, 0, nullptr);
    const VkDeviceSize vb_off = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &buf, &vb_off);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdEndRendering(cmd);
    barrier(VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy bic{};
    bic.bufferOffset = kReadbackOff;
    bic.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    bic.imageExtent = kExtent;
    vkCmdCopyImageToBuffer(cmd, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf, 1, &bic);
    vk.end_immediate(cmd);
    b2::u32 pixel = 0;
    std::memcpy(&pixel, mapped + kReadbackOff + (y * 4 + x) * 4, 4);

    vkDestroyPipeline(dev, pipe, nullptr);
    vkDestroyPipelineLayout(dev, layout, nullptr);
    if (texture) unbind_texture(dev, bindings);
    for (auto& s : stages) vkDestroyShaderModule(dev, s.module, nullptr);
    vkDestroyImageView(dev, view, nullptr);
    vkDestroyImage(dev, img, nullptr);
    vkFreeMemory(dev, img_mem, nullptr);
    vkDestroyBuffer(dev, buf, nullptr);
    vkFreeMemory(dev, buf_mem, nullptr);
    return pixel;
}

// What the materials of the game do last, for each color: (color * part - fog) * less + fog
void test_shade_before_fog(b2::gfx::VkContext& vk) {
    using b2::u32;
    using b2::u64;
    constexpr float kColor[] = {0.3f, 0.55f, 1.4f}, kFog[] = {0.2f, 0.1f, 0.4f}, kPart = 0.5f, kLess = 0.8f;
    const auto from_bank = [](u32 bank, u32 word) { return u64{bank} << 34 | u64{word} << 20; };
    const auto regs = [](u32 d, u32 a, u32 b) { return u64{b} << 39 | u64{a} << 8 | 0x70000u | d; };
    enum class Fog { FromBank, FromRegister, FromOtherWords };
    const auto material = [&](Fog fog) {
        std::vector<u64> code = {sass_mov32i(3, kFloatOne), sass_mov32i(8, std::bit_cast<u32>(kPart)), sass_mov32i(9, std::bit_cast<u32>(kLess))};
        for (u32 i = 0; i < 3; ++i) {
            const u32 word = fog == Fog::FromOtherWords ? i + 1 : i;
            code.push_back(sass_mov32i(10 + i, std::bit_cast<u32>(kColor[i])));
            if (fog == Fog::FromRegister) {
                code.push_back(0x4C98078000070000ULL | from_bank(9, 4 + word) | (20 + i));  // MOV R20, c[9][4]
                code.push_back(0x5982000000000000ULL | regs(14 + i, 10 + i, 20 + i) | u64{8} << 20);  // FFMA R14, R10, R8, -R20
                code.push_back(0x5980000000000000ULL | regs(i, 14 + i, 20 + i) | u64{9} << 20);
            } else {
                code.push_back(0x5182000000000000ULL | regs(14 + i, 10 + i, 8) | from_bank(9, 4 + word));
                code.push_back(0x5180000000000000ULL | regs(i, 14 + i, 9) | from_bank(9, 4 + word));
            }
        }
        code.push_back(kExit);
        return code;
    };
    // A quarter of the light, for something at the depth of the triangle, which is 1, or for something else
    const auto picture_of = [&](float light, float depth, bool has_shade) {
        TestTexture t;
        t.side = 4;
        t.handle = 77u;
        t.ambient_occlusion = true;
        t.has_shade = has_shade;
        std::copy(std::begin(kFog), std::end(kFog), t.fog);
        for (u32 i = 0; i < 16; ++i) {
            const float pixel[] = {light, depth, 0, 0};
            t.pixels.insert(t.pixels.end(), reinterpret_cast<const b2::u8*>(pixel), reinterpret_cast<const b2::u8*>(pixel) + 16);
        }
        return t;
    };
    const auto shown = [&](Fog fog, const TestTexture& texture) {
        const u32 pixel = render_fragment_sass(vk, material(fog), 0, {}, 1, 1, 0, &texture);
        return std::array<float, 3>{(pixel & 255) / 255.0f, (pixel >> 8 & 255) / 255.0f, (pixel >> 16 & 255) / 255.0f};
    };
    const auto wanted = [&](u32 i, float light, u32 word) {
        const float color = kColor[i] * kPart, bright = color * color;
        const float a = 2.0404f * bright - 0.3324f, b = -4.7951f * bright + 0.6417f, c = 2.7552f * bright + 0.6903f;
        const float more = std::min(std::max(((light * a + b) * light + c) * light, light), 1.0f);
        return (color * std::sqrt(more) - kFog[word]) * kLess + kFog[word];
    };
    for (const Fog fog : {Fog::FromBank, Fog::FromRegister}) {
        for (const float light : {1.0f, 0.6f, 0.25f}) {
            const auto here = shown(fog, picture_of(light, 1.0f, true)), behind = shown(fog, picture_of(light, 1.5f, true)), off = shown(fog, picture_of(light, 1.0f, false));
            for (u32 i = 0; i < 3; ++i) {
                CHECK(std::abs(here[i] - wanted(i, light, i)) < 0.004f);
                CHECK(std::abs(behind[i] - wanted(i, 1.0f, i)) < 0.004f && std::abs(off[i] - wanted(i, 1.0f, i)) < 0.004f);
            }
        }
    }
    // Other shaders stay as they are, and so do all of them without the option
    b2::gfx::CompiledShader with, without;
    CHECK(compile_sass(5u, material(Fog::FromOtherWords), with, {}, false, false, false, false, true) && compile_sass(5u, material(Fog::FromOtherWords), without));
    CHECK(with.spirv == without.spirv);
    CHECK(compile_sass(5u, material(Fog::FromBank), with, {}, false, false, false, false, true) && compile_sass(5u, material(Fog::FromBank), without));
    CHECK(with.spirv != without.spirv);
}

void test_ambient_occlusion(b2::gfx::VkContext& vk) {
    using namespace b2::gfx;
    using b2::u32;
    using Method = b2::platform::AmbientOcclusion;
    CHECK(AmbientOcclusion::pixels_for(720) == 1 && AmbientOcclusion::pixels_for(2160) == 1 && AmbientOcclusion::pixels_for(2880) == 2 && AmbientOcclusion::pixels_for(4320) == 2);
    CHECK(AmbientOcclusion::pictures_for(2160) == 4 && AmbientOcclusion::pictures_for(4320) == 1);

    // A floor 1 below the camera, a wall 5 away from it, and a post 2 away. The depth is the one that the game would have.
    constexpr u32 kWidth = 320, kHeight = 180;
    constexpr float kNear = 0.1f, kRange = 9999.9f, kAcross = 0.8f, kDown = 0.45f;
    const auto view_depth = [](u32 x, u32 y) {
        const float right = ((x + 0.5f) / kWidth * 2 - 1) * kAcross, up = (1 - (y + 0.5f) / kHeight * 2) * kDown;
        if (std::abs(right * 2 - 0.6f) < 0.05f) return 2.0f;
        return up < -0.2f ? -1.0f / up : 5.0f;
    };
    VkDevice dev = vk.device();
    ImageMemory memory;
    auto ici = vk_init<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = VK_FORMAT_R32_SFLOAT;
    ici.extent = {kWidth, kHeight, 1};
    ici.mipLevels = ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkImage depth = VK_NULL_HANDLE;
    CHECK(vkCreateImage(dev, &ici, nullptr, &depth) == VK_SUCCESS);
    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(dev, depth, &req);
    const auto place = memory.allocate(vk, req, true);
    vkBindImageMemory(dev, depth, place.memory, place.offset);
    auto ivci = vk_init<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
    ivci.image = depth;
    ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    ivci.format = ici.format;
    ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageView view = VK_NULL_HANDLE;
    CHECK(vkCreateImageView(dev, &ivci, nullptr, &view) == VK_SUCCESS);

    constexpr VkDeviceSize kCamera = 256;
    VkBuffer up = VK_NULL_HANDLE, down = VK_NULL_HANDLE, values = VK_NULL_HANDLE;
    VkDeviceMemory up_memory = VK_NULL_HANDLE, down_memory = VK_NULL_HANDLE, values_memory = VK_NULL_HANDLE;
    auto* const depths = reinterpret_cast<float*>(new_buffer(vk, kWidth * kHeight * 4, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, up, up_memory));
    const auto* const seen = reinterpret_cast<const u32*>(new_buffer(vk, kWidth * kHeight * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, down, down_memory));
    auto* const camera = reinterpret_cast<float*>(new_buffer(vk, 4096, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, values, values_memory)) + kCamera / 4;
    std::memset(camera, 0, AmbientOcclusion::kCameraSize);
    camera[4 * 4] = 1 / kAcross;
    camera[5 * 4 + 1] = 1 / kDown;
    camera[28 * 4] = kNear;
    camera[28 * 4 + 1] = kRange;
    for (u32 y = 0; y < kHeight; ++y) {
        for (u32 x = 0; x < kWidth; ++x) depths[y * kWidth + x] = (kNear + kRange) / kRange * (1 - kNear / view_depth(x, y));
    }
    VkCommandBuffer cmd = vk.begin_immediate();
    transition_raw(cmd, depth, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = ici.extent;
    vkCmdCopyBufferToImage(cmd, up, depth, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    transition_raw(cmd, depth, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    vk.end_immediate(cmd);

    for (const Method method : {Method::XeGtao, Method::GtVbao}) {
        AmbientOcclusion occlusion;
        CHECK(!occlusion.ready() && occlusion.start(vk, memory, method, {kWidth, kHeight}, values) && occlusion.ready() && occlusion.pixels() == 1);
        if (!occlusion.ready()) return;
        u32 made = 0;
        for (u32 command_buffer = 0; command_buffer < 2; ++command_buffer) {
            cmd = vk.begin_immediate();
            occlusion.begin(command_buffer);
            for (made = 0; made < 100 && occlusion.make(cmd, view, kCamera); ++made) {}
            transition_raw(cmd, occlusion.result_image(), VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            vkCmdCopyImageToBuffer(cmd, occlusion.result_image(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, down, 1, &copy);
            transition_raw(cmd, occlusion.result_image(), VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            vk.end_immediate(cmd);
        }
        CHECK(made == 8);
        const auto value_of = [](u32 half) { return std::ldexp(static_cast<float>(half & 0x3FF) + ((half >> 10 & 31) ? 1024.0f : 0.0f), static_cast<int>(std::max(half >> 10 & 31, 1u)) - 25); };
        const auto light_at = [&](u32 x, u32 y) { return value_of(seen[y * kWidth + x] & 0xFFFF); };
        const auto light_of_row = [&](u32 y) {  // Without the grain
            float sum = 0;
            for (u32 x = 40; x < 140; ++x) sum += light_at(x, y);
            return sum / 100;
        };
        bool right_depth = true;
        for (u32 y = 0; y < kHeight; ++y) {
            for (u32 x = 0; x < kWidth; ++x) right_depth &= std::abs(value_of(seen[y * kWidth + x] >> 16) / view_depth(x, y) - 1) < 0.002f;
        }
        CHECK(right_depth);
        // All of it on the wall and on the floor near the camera, and the least where they meet, which is row 130: there it would be a half
        CHECK(light_of_row(40) > 0.97f && light_of_row(80) > 0.97f && light_of_row(175) > 0.97f);
        CHECK(light_of_row(129) > 0.4f && light_of_row(129) < 0.65f && light_of_row(130) < 0.75f && light_of_row(140) > 0.95f);
        for (u32 y = 100; y < 129; ++y) CHECK(light_of_row(y + 1) < light_of_row(y) + 0.02f);
        // The post is much too far from the wall for shade
        for (u32 x = 200; x < 240; ++x) CHECK(light_at(x, 60) > 0.9f);
        occlusion.stop();
        CHECK(!occlusion.ready());
    }
    vkDestroyImageView(dev, view, nullptr);
    vkDestroyImage(dev, depth, nullptr);
    memory.release(dev, place);
    memory.shutdown(dev);
    for (const auto& [buffer, bytes] : {std::pair{up, up_memory}, {down, down_memory}, {values, values_memory}}) {
        vkDestroyBuffer(dev, buffer, nullptr);
        vkFreeMemory(dev, bytes, nullptr);
    }
}

void test_maxwell_sync_control_flow(b2::gfx::VkContext& vk) {
    // Output is RGBA8 with R in the low byte. Blue is written after the reconvergence point, so it must always be set.
    constexpr b2::u32 kRed = 0x000000FFu, kGreen = 0x0000FF00u, kBlueAlpha = 0xFFFF0000u;
    for (b2::u32 cond = 0; cond < 2; ++cond) {
        // if (cond) red = 1; else green = 1;   both sides end in SYNC
        const std::vector<b2::u64> if_else = {
            sass_mov32i(3, kFloatOne),
            sass_mov32i(20, cond),
            sass_isetp_ne_zero(20),
            sass_ssy(3, 9),
            sass_bra(4, 7, 0),  // @P0 BRA 7
            sass_mov32i(1, kFloatOne),
            sass_sync(),
            sass_mov32i(0, kFloatOne),
            sass_sync(),
            sass_mov32i(2, kFloatOne),
            kExit,
        };
        CHECK(render_fragment_sass(vk, if_else) == ((cond ? kRed : kGreen) | kBlueAlpha));

        // if (cond) red = 1;   the skip is a predicated SYNC and there is no BRA (the form Bayonetta 2 uses)
        const std::vector<b2::u64> predicated_sync = {
            sass_mov32i(3, kFloatOne),
            sass_mov32i(20, cond),
            sass_isetp_ne_zero(20),
            sass_ssy(3, 7),
            sass_sync(8),  // @!P0 SYNC
            sass_mov32i(0, kFloatOne),
            sass_sync(),
            sass_mov32i(2, kFloatOne),
            kExit,
        };
        CHECK(render_fragment_sass(vk, predicated_sync) == ((cond ? kRed : 0u) | kBlueAlpha));
    }

    // Nested SSY: the first SYNC goes to the inner target, the second one to the outer target.
    const std::vector<b2::u64> nested = {
        sass_mov32i(3, kFloatOne),
        sass_ssy(1, 8),
        sass_ssy(2, 5),
        sass_sync(),
        sass_mov32i(0, kFloatOne),  // skipped
        sass_mov32i(1, kFloatOne),  // inner target
        sass_sync(),
        sass_mov32i(0, kFloatOne),  // skipped
        sass_mov32i(2, kFloatOne),  // outer target
        kExit,
    };
    CHECK(render_fragment_sass(vk, nested) == (kGreen | kBlueAlpha));

    // A SYNC without a matching SSY must be reported, not silently ignored.
    b2::gfx::CompiledShader cs;
    CHECK(compile_sass(5u, {sass_sync(), kExit}, cs));
    CHECK(cs.num_unsupported == 1);
}

// A shader that nests more SSY than the translator follows must be reported, not translated with the SYNC missing.
void test_maxwell_sync_limit(b2::gfx::VkContext& vk) {
    constexpr b2::u32 kNested = 20;
    std::vector<b2::u64> code;
    for (b2::u32 i = 0; i < kNested; ++i) code.push_back(sass_ssy(i, kNested + 1));
    code.push_back(sass_sync());
    code.push_back(kExit);
    b2::gfx::CompiledShader out;
    CHECK(compile_sass(5u, code, out));
    CHECK(out.num_unsupported == 1);

    // One path to the SYNC fits and the other is cut short. The known jump must keep working, but it may not be the only one.
    constexpr b2::u32 kSync = 8 + kNested, kEnd = kSync + 2;
    code = {
        sass_mov32i(0, kFloatOne),
        sass_mov32i(1, 0),
        sass_mov32i(2, 0),
        sass_mov32i(3, 0),
        sass_mov32i(20, 1),
        sass_isetp_ne_zero(20),
        sass_ssy(6, kEnd),
        sass_bra(7, kSync, 0),
    };
    for (b2::u32 i = 8; i < kSync; ++i) code.push_back(sass_ssy(i, kSync + 1));
    code.push_back(sass_sync());
    code.push_back(sass_mov32i(0, 0));  // skipped by the jump
    code.push_back(kExit);
    CHECK(render_fragment_sass(vk, code, 1) == 0xFFu);
}

// FMUL can scale its result. Ignoring that made the radial blur, which averages four samples, four times too bright.
void test_maxwell_fmul_scale(b2::gfx::VkContext& vk) {
    constexpr b2::u32 kHalf = 0x3F000000u, k32Of255 = 0x3E008081u;
    constexpr b2::u32 kExpected[7] = {16, 8, 4, 2, 128, 64, 32};  // none, /2, /4, /8, *8, *4, *2
    for (b2::u64 scale = 0; scale < 7; ++scale) {
        const std::vector<b2::u64> code = {
            sass_mov32i(20, k32Of255),
            sass_mov32i(21, kHalf),
            0x5C68000001571400ULL | (scale << 41),  // FMUL R0, R20, R21
            sass_mov32i(1, 0),
            sass_mov32i(2, 0),
            sass_mov32i(3, 0),
            kExit,
        };
        CHECK(render_fragment_sass(vk, code) == kExpected[scale]);
    }
}

constexpr b2::u32 kByteOne = 0x3B808081u;  // 1/255
constexpr b2::u64 sass_fmul(b2::u32 rd, b2::u32 ra, b2::u32 rb) { return 0x5C68000000070000ULL | (b2::u64(rb) << 20) | (ra << 8) | rd; }
constexpr b2::u64 sass_fragcoord(b2::u32 rd, b2::u32 axis) { return 0xE003FF870FF7FF00ULL | (b2::u64(axis * 4) << 28) | rd; }  // IPA
constexpr b2::u64 sass_fsetp_lt_one(b2::u32 ra) { return 0x36B183BF80070007ULL | (ra << 8); }                                 // P0 = (ra < 1.0)
constexpr b2::u64 sass_quad_swap(b2::u32 rd, b2::u32 ra, b2::u32 other) { return 0xEF17700CF0070000ULL | (b2::u64(other) << 20) | (ra << 8) | rd; }  // SHFL
constexpr b2::u64 sass_quad_add(b2::u32 rd, b2::u32 ra, b2::u32 rb, b2::u32 signs) {  // FSWZADD
    return 0x50F8000000070000ULL | (b2::u64(signs) << 28) | (b2::u64(rb) << 20) | (ra << 8) | rd;
}

std::size_t count_spirv_op(const b2::gfx::CompiledShader& cs, b2::u32 op, std::size_t* first = nullptr) {
    std::size_t n = 0;
    for (std::size_t i = 5; i < cs.spirv.size(); i += cs.spirv[i] >> 16) {
        if ((cs.spirv[i] & 0xFFFFu) != op) continue;
        if (n++ == 0 && first) *first = i;
    }
    return n;
}

// The corners of the sprites are in a table that comes with the shader. Reading zeros from it made the particles invisible.
void test_maxwell_constant_table(b2::gfx::VkContext& vk) {
    const std::vector<b2::u32> table = {0, 0, 0, 0, 0x3E008081u /* 32/255 */, 0x3D808081u /* 16/255 */};
    for (const b2::u32 offset : {0u, 16u, 4096u}) {
        const std::vector<b2::u64> code = {
            sass_mov32i(5, offset),
            0xEF95001000070500ULL,  // LDC.64 R0, c[1][R5]
            sass_mov32i(2, 0),
            sass_mov32i(3, 0),
            kExit,
        };
        CHECK(render_fragment_sass(vk, code, 0, table) == (offset == 16u ? 0x1020u : 0u));
    }

    // The points are limited to the largest size, which the driver of the console keeps in bank 0. Nothing else of it is known.
    const std::vector<b2::u64> limit = {
        sass_mov32i(0, kFloatOne),
        sass_mov32i(1, 0),
        sass_mov32i(2, 0),
        sass_mov32i(3, 0),
        0x4C60138018470000ULL,  // FMNMX.MIN R0, R0, c[0][0x610]
        kExit,
    };
    CHECK(render_fragment_sass(vk, limit) == 0xFFu);
    b2::gfx::CompiledShader out;
    CHECK(compile_sass(5u, {0x4C60138018570000ULL, kExit}, out));  // c[0][0x614]
    CHECK(out.num_unsupported == 1);
}

// Pixels are drawn in squares of four, and a shader can look at the other three to know how a value changes on the screen.
void test_maxwell_quad(b2::gfx::VkContext& vk) {
    for (b2::u32 y = 0; y < 2; ++y) {
        for (b2::u32 x = 0; x < 2; ++x) {
            const std::vector<b2::u64> code = {
                sass_mov32i(20, 0x41800000u),        // 16.0
                sass_mov32i(21, kByteOne),
                sass_fmul(20, 20, 21),
                sass_fragcoord(10, 0),
                sass_fragcoord(11, 1),
                sass_fmul(10, 10, 20),               // 8 and 24 along x
                sass_fmul(11, 11, 20),               // 8 and 24 along y
                sass_quad_swap(0, 10, 1),            // The x of the pixel beside
                sass_quad_swap(1, 11, 2),            // The y of the pixel above or below
                sass_quad_add(2, 0, 10, 0x99u),      // How much x grows to the right
                sass_quad_add(3, 1, 11, 0xA5u),      // How much y grows downwards
                0xF0C8000001270016ULL,               // S2R R22, SR_Y_DIRECTION
                sass_fmul(3, 3, 22),
                kExit,
            };
            const b2::u32 want = (x ? 8u : 24u) | ((y ? 8u : 24u) << 8) | (16u << 16);
            CHECK(render_fragment_sass(vk, code, 0, {}, x, y) == (want | (16u << 24)));
            CHECK(render_fragment_sass(vk, code, 0, {}, x, y, b2::gfx::kPushLowerLeftOrigin) == want);  // Now it shrinks, below zero
        }
    }
    b2::gfx::CompiledShader out;
    CHECK(compile_sass(5u, {sass_quad_swap(0, 1, 3), 0xF0C8000001370000ULL /* S2R R0, SR_THREAD_KILL */, kExit}, out));
    CHECK(out.num_unsupported == 2);
}

// A discarded pixel is not drawn, but its neighbours still need its values to choose the mipmaps.
void test_maxwell_discard(b2::gfx::VkContext& vk) {
    const std::vector<b2::u64> code = {
        sass_mov32i(20, 0x41800000u),
        sass_mov32i(21, kByteOne),
        sass_fmul(20, 20, 21),
        sass_fragcoord(10, 0),
        sass_fsetp_lt_one(10),
        0xE33000000000000FULL,  // KIL if P0: the first column
        sass_fmul(10, 10, 20),
        sass_quad_swap(0, 10, 1),
        sass_mov32i(1, kFloatOne),
        sass_mov32i(2, 0),
        sass_mov32i(3, 0),
        kExit,
    };
    CHECK(render_fragment_sass(vk, code, 0, {}, 0, 1) == 0u);
    CHECK(render_fragment_sass(vk, code, 0, {}, 1, 1) == 0xFF08u);

    // Discarding everything, with and without jumps
    CHECK(render_fragment_sass(vk, {sass_mov32i(0, kFloatOne), 0xE33000000007000FULL, kExit}) == 0u);
    CHECK(render_fragment_sass(vk, {sass_mov32i(0, kFloatOne), sass_isetp_ne_zero(0), sass_bra(2, 4, 8), 0xE33000000007000FULL, kExit}) == 0u);
}

void test_maxwell_predicate_logic(b2::gfx::VkContext& vk) {
    for (b2::u32 op = 0; op < 3; ++op) {
        for (b2::u32 i = 0; i < 4; ++i) {
            const bool a = (i & 1) != 0, b = (i & 2) != 0;
            const b2::u64 pa = a ? 7u : 15u, pb = b ? 7u : 15u;  // PT or not PT
            const std::vector<b2::u64> code = {
                sass_mov32i(0, 0),
                sass_mov32i(1, 0),
                sass_mov32i(2, 0),
                sass_mov32i(3, 0),
                0x5090038000070001ULL | (pa << 12) | (pb << 29) | (b2::u64(op) << 24),  // PSETP P0, P1, a op b
                (sass_mov32i(0, kFloatOne) & ~0xF0000ULL),                              // if P0
                (sass_mov32i(1, kFloatOne) & ~0xF0000ULL) | 0x10000ULL,                 // if P1, which is the opposite
                kExit,
            };
            const bool want = op == 0 ? (a && b) : (op == 1 ? (a || b) : (a != b));
            CHECK(render_fragment_sass(vk, code) == (want ? 0xFFu : 0xFF00u));
        }
    }
}

void test_maxwell_texture_reads(b2::gfx::VkContext& vk) {
    constexpr b2::u32 kOpSample = 87, kOpGather = 96, kOpSelectionMerge = 247;
    auto is_valid = [&](const b2::gfx::CompiledShader& cs) {
        auto smci = b2::gfx::vk_init<VkShaderModuleCreateInfo>(VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
        smci.codeSize = cs.spirv.size() * sizeof(b2::u32);
        smci.pCode = cs.spirv.data();
        VkShaderModule mod = VK_NULL_HANDLE;
        const VkResult res = vkCreateShaderModule(vk.device(), &smci, nullptr, &mod);
        if (mod != VK_NULL_HANDLE) vkDestroyShaderModule(vk.device(), mod, nullptr);
        return res == VK_SUCCESS;
    };
    // A conditional read happens in all four pixels of the square, and only its result is conditional
    b2::gfx::CompiledShader cs;
    std::size_t sample = 0, condition = 0;
    CHECK(compile_sass(5u, {0xD82000A070A00904ULL, kExit}, cs) && cs.num_unsupported == 0 && is_valid(cs) && cs.tex_slots == 1u << 1);  // TEXS if P0
    CHECK(count_spirv_op(cs, kOpSample, &sample) == 1 && count_spirv_op(cs, kOpSelectionMerge, &condition) >= 1 && sample < condition);

    // TLD4S, as the game has it, and with offsets, a depth compare and half precision
    CHECK(compile_sass(5u, {0xDF0201E020070300ULL, kExit}, cs) && cs.num_unsupported == 0 && is_valid(cs));
    CHECK(count_spirv_op(cs, kOpGather) == 1 && cs.tex_used == 1u);
    for (const b2::u32 bit : {50u, 51u, 55u}) CHECK(compile_sass(5u, {0xDF0201E020070300ULL | (1ULL << bit), kExit}, cs) && cs.num_unsupported == 1);
}

constexpr b2::u64 sass_fmul32i(b2::u32 rd, b2::u32 ra, float v) { return 0x1E00000000070000ULL | (b2::u64(std::bit_cast<b2::u32>(v)) << 20) | (ra << 8) | rd; }
constexpr b2::u64 sass_fadd32i(b2::u32 rd, b2::u32 ra, float v) { return 0x0800000000070000ULL | (b2::u64(std::bit_cast<b2::u32>(v)) << 20) | (ra << 8) | rd; }
constexpr b2::u64 sass_input(b2::u32 rd, b2::u32 place) { return 0xE003FF800FF7FF00ULL | (b2::u64(place) << 28) | rd; }  // IPA
// TEXS: R0..R3 = the texture in this slot, at (R4, R5)
constexpr b2::u64 sass_texture(b2::u32 slot) { return 0xD830000020570400ULL | (b2::u64(8 + 2 * slot) << 36); }

void test_sharper_textures(b2::gfx::VkContext& vk) {
    using b2::gfx::kSharperTexture;
    constexpr b2::u32 kSide = 32;
    TestTexture texture{kSide, std::vector<b2::u8>(kSide * kSide * 4), 5u | 9u << 20, true};
    b2::u32 seed = 1;
    for (b2::u8& v : texture.pixels) v = static_cast<b2::u8>(70 + ((seed = seed * 1664525u + 1013904223u) >> 24) % 110);
    const auto pixel = [&](int x, int y, b2::u32 c) { return static_cast<float>(texture.pixels[((y & (kSide - 1)) * kSide + (x & (kSide - 1))) * 4 + c]); };
    const auto linear = [&](float x, float y, b2::u32 c) {
        const float fx = std::floor(x - 0.5f), fy = std::floor(y - 0.5f), a = x - 0.5f - fx, b = y - 0.5f - fy;
        const int i = static_cast<int>(fx), j = static_cast<int>(fy);
        return std::lerp(std::lerp(pixel(i, j, c), pixel(i + 1, j, c), a), std::lerp(pixel(i, j + 1, c), pixel(i + 1, j + 1, c), a), b);
    };
    // The same filter written in the plain way, with one reading for each of its 16 pixels
    const auto sharper = [&](float x, float y, b2::u32 c) {
        const float fx = std::floor(x - 0.5f), fy = std::floor(y - 0.5f);
        const auto weight = [](float d) {
            constexpr float k = 0.6f;
            d = std::abs(d);
            return d < 1 ? (2 - k) * d * d * d - (3 - k) * d * d + 1 : k * (-d * d * d + 5 * d * d - 8 * d + 4);
        };
        float cubic = 0;
        for (int j = -1; j <= 2; ++j) {
            for (int i = -1; i <= 2; ++i) {
                const float px = fx + static_cast<float>(i), py = fy + static_cast<float>(j);
                cubic += weight(x - 0.5f - px) * weight(y - 0.5f - py) * pixel(static_cast<int>(px), static_cast<int>(py), c);
            }
        }
        const float blurred = (linear(x - 0.9f, y - 0.9f, c) + linear(x + 0.9f, y - 0.9f, c) + linear(x - 0.9f, y + 0.9f, c) + linear(x + 0.9f, y + 0.9f, c)) / 4;
        return std::clamp(cubic + 0.4f * (cubic - blurred), 0.0f, 255.0f);
    };
    // Draws the texture with this many of its pixels from one of the picture to the next. The filter should be there in this amount.
    const auto is_drawn = [&](float step, b2::u32 slot, float amount) {
        std::vector<b2::u64> code;
        for (b2::u32 axis = 0; axis < 2; ++axis) {
            code.push_back(sass_fragcoord(4 + axis, axis));
            code.push_back(sass_fmul32i(4 + axis, 4 + axis, step / kSide));
            code.push_back(sass_fadd32i(4 + axis, 4 + axis, (axis == 0 ? 10.3f : -2.15f) / kSide));
        }
        code.push_back(sass_texture(slot));
        code.push_back(kExit);
        for (const b2::u32 at : {0u, 3u}) {
            const b2::u32 got = render_fragment_sass(vk, code, 0, {}, at, 1, 0, &texture);
            const float x = (static_cast<float>(at) + 0.5f) * step + 10.3f, y = 1.5f * step - 2.15f;
            for (b2::u32 c = 0; c < 4; ++c) {
                const float want = std::lerp(linear(x, y, c), sharper(x, y, c), amount);
                if (std::abs(static_cast<float>(got >> 8 * c & 0xFFu) - want) > 2.0f) return false;  // The card places its readings in steps of 1/256
            }
        }
        return true;
    };
    texture.handle |= kSharperTexture;
    CHECK(is_drawn(0.25f, 0, 1) && is_drawn(0.5f, 0, 1));
    CHECK(is_drawn(0.70710678f, 0, 0.5f));                   // Half way
    CHECK(is_drawn(1.0f, 0, 0) && is_drawn(1.6f, 0, 0));     // Not larger than it is
    CHECK(is_drawn(0.25f, 1, 0) && is_drawn(0.25f, 31, 0));  // Relief, baked light and masks
    texture.sharper = false;
    CHECK(is_drawn(0.25f, 0, 0));
    texture.sharper = true;
    texture.handle &= ~kSharperTexture;
    CHECK(is_drawn(0.25f, 0, 0));

    // Nothing changes in a shader that does not read what is painted
    constexpr b2::u32 kOpFunctionCall = 57;
    for (b2::u32 slot = 0; slot < 4; ++slot) {
        const std::vector<b2::u64> code = {sass_input(4, 0x80), sass_input(5, 0x84), sass_texture(slot), kExit};
        b2::gfx::CompiledShader with, without;
        CHECK(compile_sass(5u, code, with, {}, true) && with.num_unsupported == 0 && compile_sass(5u, code, without));
        CHECK(count_spirv_op(with, kOpFunctionCall) == (slot == 0 ? 1u : 0u) && (with.spirv == without.spirv) == (slot != 0));
    }
}

// The four readings that every shader of the game with shadows makes, here all at the same place
std::vector<b2::u64> shadow_code(float u, float v, int count = 4) {
    std::vector<b2::u64> code = {sass_mov32i(4, std::bit_cast<b2::u32>(u)), sass_mov32i(5, std::bit_cast<b2::u32>(v))};
    code.insert(code.end(), count, sass_texture(11));
    code.push_back(kExit);
    return code;
}

void test_clean_shadows(b2::gfx::VkContext& vk) {
    constexpr b2::u32 kSide = 32;
    constexpr float kRead = 51.0f / 255, kMargins[2] = {0.2f, 0.3f};
    TestTexture texture{kSide, std::vector<b2::u8>(kSide * kSide * 4, 51), 5u | 9u << 20, false, true};
    // A surface with this slope towards the sun in one of the two zones. What was read this far from the point has to move by as
    // much as the surface comes nearer, with half a pixel more.
    float side = 1;  // Or -1, for a surface that the light comes to from the other side
    const auto is_moved = [&](int zone, float slope_x, float slope_y, float away_x, float away_y) {
        const float w = zone == 0 ? 1.0f : 2.0f;
        texture.vertex_code.clear();
        for (int i = 0; i < 2; ++i) {  // In the other zone the surface has another slope
            const float to_x = (i == zone ? slope_x : 0.9f), to_y = (i == zone ? slope_y : -0.7f), of_w = i == 0 ? 1.0f : 2.0f;
            const b2::u64 more[] = {
                sass_fmul32i(4, 0, side * of_w), sass_fmul32i(5, 1, of_w), sass_fmul32i(6, 0, side * to_x * of_w), sass_fmul32i(8, 1, to_y * of_w),
                0x5C58000000870606ULL,  // FADD R6, R6, R8
                sass_fmul32i(7, 3, of_w), sass_output(i == 0 ? 0xF0 : 0xE0, 4)};
            texture.vertex_code.insert(texture.vertex_code.end(), std::begin(more), std::end(more));
        }
        texture.vertex_code.push_back(sass_output(0x90, 0));  // Its z is 0.5
        const float settings[] = {0, kMargins[0], kMargins[1], zone == 0 ? 0.75f : 0.25f};
        std::memcpy(texture.bank13, settings, sizeof(settings));
        const float x = -0.25f * side, y = -0.25f;  // The middle of the pixel (1, 1), from -1 to 1
        const float u = (x + away_x + 1) / 2, v = ((zone == 0 ? 1.0f : 3.0f) - (y + away_y)) / 4;
        const float nearer = -(slope_x * away_x + slope_y * away_y) + std::abs(slope_x) / kSide + std::abs(slope_y) * 2 / kSide;
        const float want = kRead + std::clamp(nearer, 0.0f, 2 * kMargins[zone] / w);
        const b2::u32 got = render_fragment_sass(vk, shadow_code(u, v), 0, {}, 1, 1, 0, &texture);
        return std::abs(static_cast<float>(got & 0xFFu) - want * 255) < 1.5f && got >> 8 == 0x333333u;
    };
    for (int zone = 0; zone < 2; ++zone) {
        for (const float away : {-0.1f, 0.1f}) {
            side = -side;
            CHECK(is_moved(zone, 0.8f, 0, away, 0) && is_moved(zone, 0, 0.8f, 0, away));
            side = -side;
            CHECK(is_moved(zone, 0.8f, 0, away, 0) && is_moved(zone, 0, 0.8f, 0, away));
            CHECK(is_moved(zone, -0.6f, 0.3f, away, 0) && is_moved(zone, -0.6f, 0.3f, 0, away));
            CHECK(is_moved(zone, 40, 0, away, 0));  // Almost in line with the light: not more than the limit
        }
        CHECK(is_moved(zone, 0, 0, 0.1f, 0));  // Straight to the sun
    }

    // Only the shaders that look for the shadows in the way the game does, and only with the option
    constexpr b2::u32 kOpFunctionCall = 57;
    for (int count = 3; count <= 5; ++count) {
        b2::gfx::CompiledShader with, without;
        CHECK(compile_sass(5u, shadow_code(0, 0, count), with, {}, false, true) && compile_sass(5u, shadow_code(0, 0, count), without));
        CHECK(count_spirv_op(with, kOpFunctionCall) == (count == 4 ? 4u : 0u) && (with.spirv == without.spirv) == (count != 4));
    }
    // Together with the sharper filter
    std::vector<b2::u64> code = shadow_code(0.5f, 0.5f);
    code.insert(code.begin(), sass_texture(0));
    texture.sharper = true;
    CHECK(render_fragment_sass(vk, code, 0, {}, 1, 1, 0, &texture) >> 8 == 0x333333u);
}

// The game streams models into a CPU_UNCACHED pool without flushing it, so the GPU has to see writes made
// after the buffer was created. A stale copy of that pool made every character invisible.
void test_host_memory_import(b2::gfx::VkContext& vk) {
    constexpr VkDeviceSize kSize = 64 * 1024;
    constexpr std::align_val_t kAlign{64 * 1024};
    auto* host = static_cast<b2::u32*>(::operator new(kSize, kAlign));
    std::memset(host, 0, kSize);

    VkBuffer src = VK_NULL_HANDLE, dst = VK_NULL_HANDLE;
    VkDeviceMemory src_mem = VK_NULL_HANDLE, dst_mem = VK_NULL_HANDLE;
    if (vk.import_host_buffer(host, kSize, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, src, src_mem)) {
        VkDevice dev = vk.device();
        auto bci = b2::gfx::vk_init<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
        bci.size = kSize;
        bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        CHECK(vkCreateBuffer(dev, &bci, nullptr, &dst) == VK_SUCCESS);
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(dev, dst, &req);
        auto mai = b2::gfx::vk_init<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = vk.find_memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        CHECK(vkAllocateMemory(dev, &mai, nullptr, &dst_mem) == VK_SUCCESS);
        CHECK(vkBindBufferMemory(dev, dst, dst_mem, 0) == VK_SUCCESS);
        void* mapped = nullptr;
        CHECK(vkMapMemory(dev, dst_mem, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);

        for (b2::u32 round = 1; round <= 2; ++round) {
            for (b2::u32 i = 0; i < kSize / 4; ++i) host[i] = i * 2654435761u + round;
            VkCommandBuffer cmd = vk.begin_immediate();
            const VkBufferCopy region{0, 0, kSize};
            vkCmdCopyBuffer(cmd, src, dst, 1, &region);
            vk.end_immediate(cmd);
            CHECK(std::memcmp(mapped, host, kSize) == 0);
        }

        vkDestroyBuffer(dev, dst, nullptr);
        vkFreeMemory(dev, dst_mem, nullptr);
        vkDestroyBuffer(dev, src, nullptr);
        vkFreeMemory(dev, src_mem, nullptr);
    } else {
        std::printf("  [host import] not supported on this device, skipped\n");
    }

    CHECK(!vk.import_host_buffer(reinterpret_cast<b2::u8*>(host) + 16, kSize / 2, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, src, src_mem));
    CHECK(src == VK_NULL_HANDLE && src_mem == VK_NULL_HANDLE);
    ::operator delete(host, kAlign);
}

// A draw must get the part of its own shader whether a background thread compiled it, is compiling it or never saw it.
// Two threads that need the same shader at once: the second waits for the first one to compile it.
void test_shader_parts_shared_wait() {
    static std::mutex mtx;
    static std::condition_variable cv;
    static bool compiling = false;
    static int returned = 0;
    const auto real_create = vkCreateGraphicsPipelines;
    const auto real_destroy = vkDestroyPipeline;
    vkCreateGraphicsPipelines = [](VkDevice, VkPipelineCache, b2::u32, const VkGraphicsPipelineCreateInfo*,
                                   const VkAllocationCallbacks*, VkPipeline* out) {
        { std::lock_guard<std::mutex> lk(mtx); compiling = true; }
        cv.notify_all();
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        *out = reinterpret_cast<VkPipeline>(std::uintptr_t{0x1234});
        return VK_SUCCESS;
    };
    vkDestroyPipeline = [](VkDevice, VkPipeline, const VkAllocationCallbacks*) {};

    auto* parts = new b2::gfx::ShaderParts;  // Left behind if a thread never comes back
    parts->start(VK_NULL_HANDLE, VK_NULL_HANDLE, 0);
    const auto get = [parts] {
        parts->get({42, VK_SHADER_STAGE_VERTEX_BIT}, VK_NULL_HANDLE);
        { std::lock_guard<std::mutex> lk(mtx); ++returned; }
        cv.notify_all();
    };
    std::unique_lock<std::mutex> lk(mtx);
    std::thread first(get);
    cv.wait(lk, [] { return compiling; });
    std::thread second(get);
    const bool both = cv.wait_for(lk, std::chrono::seconds(5), [] { return returned == 2; });
    lk.unlock();
    CHECK(both);
    if (both) {
        first.join();
        second.join();
        parts->stop();
        delete parts;
    } else {
        first.detach();
        second.detach();
    }
    vkCreateGraphicsPipelines = real_create;
    vkDestroyPipeline = real_destroy;
}

void test_shader_parts(b2::gfx::VkContext& vk) {
    if (!vk.has_pipeline_library()) {
        std::printf("  [shader parts] not supported on this device, skipped\n");
        return;
    }
    using b2::gfx::vk_init;
    VkDevice dev = vk.device();
    const VkPushConstantRange pcr{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16};
    auto plci = vk_init<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
    plci.pushConstantRangeCount = 1;
    plci.pPushConstantRanges = &pcr;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    CHECK(vkCreatePipelineLayout(dev, &plci, nullptr, &layout) == VK_SUCCESS);

    struct Shader {
        b2::gfx::ShaderParts::Key key;
        std::vector<b2::u32> spirv;
        VkShaderModule module = VK_NULL_HANDLE;
    };
    std::vector<Shader> shaders(40);
    for (b2::u32 i = 0; i < shaders.size(); ++i) {
        b2::gfx::CompiledShader cs;
        CHECK(compile_sass(5u, {sass_mov32i(0, i), sass_mov32i(1, 0), sass_mov32i(2, 0), sass_mov32i(3, 0), kExit}, cs));
        auto smci = vk_init<VkShaderModuleCreateInfo>(VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
        smci.codeSize = cs.spirv.size() * sizeof(b2::u32);
        smci.pCode = cs.spirv.data();
        CHECK(vkCreateShaderModule(dev, &smci, nullptr, &shaders[i].module) == VK_SUCCESS);
        shaders[i].key = {b2::gfx::hash_spirv(cs.spirv), VK_SHADER_STAGE_FRAGMENT_BIT};
        shaders[i].spirv = std::move(cs.spirv);
    }

    b2::gfx::ShaderParts parts;
    for (int round = 0; round < 2; ++round) {  // It can start again after a stop
        parts.start(dev, layout, 2);
        for (std::size_t i = 0; i < shaders.size(); i += 2) parts.enqueue(shaders[i].key, shaders[i].spirv, i % 4 == 0);
        std::set<VkPipeline> distinct;
        for (const auto& s : shaders) {
            const VkPipeline part = parts.get(s.key, s.module);
            CHECK(part != VK_NULL_HANDLE);
            CHECK(parts.get(s.key, s.module) == part);
            distinct.insert(part);
        }
        CHECK(distinct.size() == shaders.size());
        parts.stop();
    }
    parts.start(dev, layout, 1);
    for (const auto& s : shaders) parts.enqueue(s.key, s.spirv, true);
    parts.stop();  // With shaders still queued

    for (const auto& s : shaders) vkDestroyShaderModule(dev, s.module, nullptr);
    vkDestroyPipelineLayout(dev, layout, nullptr);
}

// A game may read a counter right after nvnSyncWait, without invalidating the memory range first.
void test_sync_wait_delivers_counters() {
    constexpr b2::u64 kSync = 0x100, kCmdBuf = 0x200, kQueue = 0x300, kHandles = 0x400, kReport = 0x11000;
    constexpr b2::u64 kSamplesPassed = 1, kStale = 0xDEADBEEFDEADBEEFull;
    std::vector<b2::u8> mem(0x20000);
    b2::rt::mem_attach_external(mem.data(), mem.size(), 0);
    b2::gfx::nvn_config().headless = true;
    const auto call = [](const char* name, std::initializer_list<b2::u64> args) {
        b2::rt::CpuContext ctx{};
        std::size_t i = 0;
        for (b2::u64 a : args) ctx.x[i++] = a;
        b2::gfx::nvn_resolve_proc(name)(ctx);
        return ctx.x[0];
    };
    b2::rt::mem_write<b2::u64>(kReport, kStale);
    call("nvnCommandBufferBeginRecording", {kCmdBuf});
    call("nvnCommandBufferResetCounter", {kCmdBuf, kSamplesPassed});
    call("nvnCommandBufferReportCounter", {kCmdBuf, kSamplesPassed, kReport});
    b2::rt::mem_write<b2::u64>(kHandles, call("nvnCommandBufferEndRecording", {kCmdBuf}));
    call("nvnQueueSubmitCommands", {kQueue, 1, kHandles});
    call("nvnQueueFenceSync", {kQueue, kSync, 0, 0});
    CHECK(call("nvnSyncWait", {kSync, ~0ull}) <= 1);
    CHECK(b2::rt::mem_read<b2::u64>(kReport) == 0);  // nothing was drawn
    b2::gfx::nvn_shutdown();
}

// What is drawn to a picture with more light than white is cut by the shader, and only there
void test_light_of_draws(b2::gfx::VkContext& vk) {
    const auto set = [](b2::u32 reg, float v) { return 0x0100000000070F00ULL | (static_cast<b2::u64>(std::bit_cast<b2::u32>(v)) << 20) | reg; };  // MOV32I
    const std::vector<b2::u64> code = {set(0, 3.0f), set(1, -1.0f), set(2, 0.5f), set(3, 2.0f), kExit};
    const auto drawn = [&](float light, float most) {
        const std::array<float, 2> values{light, most};
        return render_fragment_sass(vk, code, 0, {}, 1, 1, 0, nullptr, &values);
    };
    const auto is = [](b2::u32 pixel, int r, int g, int b, int a) {
        const auto near_to = [&](int shift, int v) { return std::abs(static_cast<int>(pixel >> shift & 0xFF) - v) <= 1; };
        return near_to(0, r) && near_to(8, g) && near_to(16, b) && near_to(24, a);
    };
    CHECK(is(render_fragment_sass(vk, code), 255, 0, 128, 255));
    CHECK(is(drawn(0, 0), 255, 0, 128, 255));       // As it is, and the card cuts it
    CHECK(is(drawn(0.25f, 1), 64, 0, 32, 255));     // Cut at white first
    CHECK(is(drawn(0.25f, 100), 191, 0, 32, 255));  // Not cut
}

// The shader that makes the finished picture, here with the same color in all that it reads
void test_light_of_scene(b2::gfx::VkContext& vk) {
    constexpr float kScale = 1.0f / 8;
    constexpr b2::u64 kReadsMade = 3;  // Of the curve, one for each color
    const auto code = [&](b2::u32 waves, b2::u32 curves, bool shows_scene) {
        std::vector<b2::u64> made = {sass_mov32i(4, std::bit_cast<b2::u32>(0.5f)), sass_mov32i(5, std::bit_cast<b2::u32>(0.5f))};
        made.insert(made.end(), waves, sass_texture(3));
        made.push_back(sass_texture(0));
        if (!shows_scene) made.insert(made.end(), curves, sass_texture(2));
        for (b2::u32 c = 0; c < 3; ++c) made.push_back(sass_fmul32i(8 + c, c, kScale));
        if (shows_scene) made.insert(made.end(), curves, sass_texture(2));
        made.push_back(sass_texture(1));
        for (b2::u32 c = 0; c < 3; ++c) made.push_back(sass_fmul32i(c, 8 + c, 1));
        made.push_back(kExit);
        return made;
    };
    const auto is_drawn = [&](std::array<float, 3> color, bool scene_light, bool shows_scene, std::array<float, 3> want) {
        TestTexture texture{1, std::vector<b2::u8>(16), 5u | 9u << 20};
        texture.scene_light = scene_light;
        const float all[4] = {color[0], color[1], color[2], 1};
        std::memcpy(texture.pixels.data(), all, sizeof(all));
        const b2::u32 got = render_fragment_sass(vk, code(0, kReadsMade, shows_scene), 0, {}, 1, 1, 0, &texture);
        for (b2::u32 c = 0; c < 3; ++c) {
            if (std::abs(static_cast<float>(got >> 8 * c & 0xFFu) - std::min(want[c] * kScale, 1.0f) * 255) > 1.5f) return false;
        }
        return true;
    };
    CHECK(is_drawn({0.2f, 1, 0.5f}, true, false, {0.2f, 1, 0.5f}) && is_drawn({0.2f, 1, 0.5f}, true, true, {0.2f, 1, 0.5f}));  // Nothing above white
    CHECK(is_drawn({5, 3, 0.5f}, true, true, {1, 1, 0.5f}) && is_drawn({-2, 0.5f, 4}, true, true, {0, 0.5f, 1}));              // The curve gets it cut
    const float times = std::pow((0.2126f * 5 + 0.7152f * 3 + 0.0722f * 0.5f) / (0.2126f + 0.7152f + 0.0722f * 0.5f), 1 / 2.2f);
    CHECK(is_drawn({5, 3, 0.5f}, true, false, {5 * times, 3 * times, 0.5f * times}));  // What comes out of it gets the rest

    // Only in the shaders of the game that make it, and only with the option
    for (b2::u32 waves = 0; waves <= 2; ++waves) {
        for (b2::u32 curves = 2; curves <= 4; ++curves) {
            b2::gfx::CompiledShader with, without;
            const std::vector<b2::u64> made = code(waves, curves, false);
            CHECK(compile_sass(5u, made, with, {}, false, false, false, true) && compile_sass(5u, made, without) && with.num_unsupported == 0);
            const bool joins = waves <= 1 && curves == 3;
            CHECK(with.joins_picture == joins && without.joins_picture == joins && (with.spirv == without.spirv) == !joins);
        }
    }
    for (b2::u32 inputs = 2; inputs <= 3; ++inputs) {  // A surface also gets its colors, its directions and more
        std::vector<b2::u64> made = code(0, 3, false);
        for (b2::u32 i = 0; i < inputs; ++i) made.insert(made.begin(), sass_input(20, 0x80 + 4 * i));
        b2::gfx::CompiledShader out;
        CHECK(compile_sass(5u, made, out) && out.num_unsupported == 0 && out.joins_picture == (inputs == 2));
    }
}

// The colors in a window with HDR, against the same formulas made here
void test_light_output(b2::gfx::VkContext& vk) {
    using namespace b2::gfx;
    using b2::platform::Hdr;
    using b2::u32;
    const VkDevice dev = vk.device();
    CHECK(std::abs(pq_of_nits(100) - 0.508078) < 1e-5 && std::abs(pq_of_nits(203) - 0.580689) < 1e-5 && std::abs(pq_of_nits(10000) - 1) < 1e-9);
    CHECK(std::abs(nits_of_pq(pq_of_nits(203)) - 203) < 1e-6);
    CHECK(value_for_light(1, false) == 1 && value_for_light(1, true) == 1 && std::abs(value_for_light(4, false) - 1.8779f) < 1e-3f);

    LightOutput output;
    CHECK(output.start(vk));
    ImageMemory memory;
    std::vector<ImageMemory::Allocation> places;
    const auto new_image = [&](VkExtent2D size, VkFormat format, VkImageUsageFlags usage) {
        auto ici = vk_init<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.format = format;
        ici.extent = {size.width, size.height, 1};
        ici.mipLevels = ici.arrayLayers = 1;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.usage = usage;
        VkImage image = VK_NULL_HANDLE;
        CHECK(vkCreateImage(dev, &ici, nullptr, &image) == VK_SUCCESS);
        VkMemoryRequirements req{};
        vkGetImageMemoryRequirements(dev, image, &req);
        places.push_back(memory.allocate(vk, req, false));
        vkBindImageMemory(dev, image, places.back().memory, places.back().offset);
        return image;
    };
    using Color = std::array<double, 3>;
    // Shows a picture whose pixels are `color(x, y)`. Returns those of the window as light in nits, in the colors of the picture.
    const auto show = [&](VkExtent2D from, VkExtent2D window, const ScreenLight& light, const std::function<Color(u32, u32)>& color) {
        constexpr VkImageUsageFlags kRead = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        const VkFormat format = light.signal == Hdr::Hdr10 ? VK_FORMAT_A2B10G10R10_UNORM_PACK32 : VK_FORMAT_R16G16B16A16_SFLOAT;
        ShownPicture picture{new_image(from, LightOutput::kPicture, kRead), LightOutput::kPicture, from, {}};
        for (u32 n = 1; n <= halvings(from, window); ++n) picture.halves.push_back(new_image({from.width >> n, from.height >> n}, LightOutput::kPicture, kRead));
        const VkImage to = new_image(window, format, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
        auto ivci = vk_init<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
        ivci.image = to;
        ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ivci.format = format;
        ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkImageView view = VK_NULL_HANDLE;
        CHECK(vkCreateImageView(dev, &ivci, nullptr, &view) == VK_SUCCESS);

        // With all the bits of 32-bit numbers, and a copy between two images to make 16 of them
        VkBuffer up = VK_NULL_HANDLE, down = VK_NULL_HANDLE;
        VkDeviceMemory up_memory = VK_NULL_HANDLE, down_memory = VK_NULL_HANDLE;
        auto* const written = reinterpret_cast<float*>(new_buffer(vk, VkDeviceSize{16} * from.width * from.height, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, up, up_memory));
        const b2::u8* const read = new_buffer(vk, VkDeviceSize{8} * window.width * window.height, VK_BUFFER_USAGE_TRANSFER_DST_BIT, down, down_memory);
        for (u32 y = 0; y < from.height; ++y) {
            for (u32 x = 0; x < from.width; ++x) {
                const Color c = color(x, y);
                for (u32 i = 0; i < 4; ++i) written[(y * from.width + x) * 4 + i] = i < 3 ? static_cast<float>(c[i]) : 1.0f;
            }
        }
        const VkImage exact = new_image(from, VK_FORMAT_R32G32B32A32_SFLOAT, kRead);
        VkCommandBuffer cmd = vk.begin_immediate();
        const auto change = [&](VkImage image, VkImageLayout a, VkImageLayout b) { transition_raw(cmd, image, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, a, b); };
        change(exact, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        change(picture.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkBufferImageCopy copy{};
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {from.width, from.height, 1};
        vkCmdCopyBufferToImage(cmd, up, exact, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
        change(exact, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        VkImageBlit blit{};
        blit.srcSubresource = blit.dstSubresource = copy.imageSubresource;
        blit.srcOffsets[1] = blit.dstOffsets[1] = {static_cast<b2::i32>(from.width), static_cast<b2::i32>(from.height), 1};
        vkCmdBlitImage(cmd, exact, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, picture.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_NEAREST);
        change(picture.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        CHECK(output.draw(cmd, 1, picture, to, view, format, window, light));
        change(to, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        copy.imageExtent = {window.width, window.height, 1};
        vkCmdCopyImageToBuffer(cmd, to, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, down, 1, &copy);
        vk.end_immediate(cmd);

        std::vector<Color> out(std::size_t{window.width} * window.height);
        for (std::size_t i = 0; i < out.size(); ++i) {
            if (light.signal == Hdr::ScRgb) {
                b2::u16 half[4];
                std::memcpy(half, read + i * 8, 8);
                const auto to_double = [](b2::u16 h) { return h < 0x400 ? h * 0x1p-24 : std::ldexp(1024 + (h & 0x3FF), (h >> 10) - 25); };  // None is negative
                for (u32 c = 0; c < 3; ++c) out[i][c] = 80 * to_double(half[c]);
                continue;
            }
            u32 bits = 0;
            std::memcpy(&bits, read + i * 4, 4);
            double wide[3];
            for (u32 c = 0; c < 3; ++c) wide[c] = nits_of_pq((bits >> (10 * c) & 0x3FF) / 1023.0);
            constexpr double kFromWide[3][3] = {{1.660491, -0.587641, -0.072850}, {-0.124550, 1.132900, -0.008349}, {-0.018151, -0.100579, 1.118730}};
            for (u32 c = 0; c < 3; ++c) out[i][c] = kFromWide[c][0] * wide[0] + kFromWide[c][1] * wide[1] + kFromWide[c][2] * wide[2];
        }
        for (const VkBuffer b : {up, down}) vkDestroyBuffer(dev, b, nullptr);
        for (const VkDeviceMemory m : {up_memory, down_memory}) vkFreeMemory(dev, m, nullptr);
        vkDestroyImageView(dev, view, nullptr);
        for (const VkImage i : {picture.image, exact, to}) vkDestroyImage(dev, i, nullptr);
        for (const VkImage i : picture.halves) vkDestroyImage(dev, i, nullptr);
        for (const auto& p : places) memory.release(dev, p);
        places.clear();
        return out;
    };

    constexpr VkExtent2D kSame{16, 9};
    const auto greys = [](u32 x, u32 y) { const double v = (y * 16 + x) / 143.0 * 2.8; return Color{v, v, v}; };  // Up to what the game can have
    const auto light_of = [](double v, bool srgb_gamma) { return srgb_gamma && v <= 1 ? (v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4)) : std::pow(v, 2.2); };
    for (const Hdr signal : {Hdr::ScRgb, Hdr::Hdr10}) {
        const double exact = signal == Hdr::ScRgb ? 0.004 : 0.012;  // HDR10 has steps of 1 % there, and moves each pixel by up to half of one
        for (const bool srgb_gamma : {false, true}) {
            // A screen that can show all of it changes nothing
            const auto all = show(kSame, kSame, {signal, 4000, 200, 200, srgb_gamma}, greys);
            // One that cannot keeps what is not close to its limit, and shows more light where there was more
            const auto some = show(kSame, kSame, {signal, 800, 200, 200, srgb_gamma}, greys);
            for (u32 i = 0; i < all.size(); ++i) {
                const double wanted = 200 * light_of(i / 143.0 * 2.8, srgb_gamma);
                for (const double nits : all[i]) CHECK(std::abs(nits - wanted) <= 0.05 + exact * wanted);
                if (wanted < 500) CHECK(std::abs(some[i][1] - wanted) <= 0.05 + exact * wanted);
                CHECK(some[i][1] < 800 * (1 + exact) && (i == 0 || some[i][1] >= some[i - 1][1] * (1 - 2 * exact) - 0.05));
            }
            CHECK(some.back()[1] > 780);
        }
        // Colors stay the same color when there is less light
        const auto colors = show(kSame, kSame, {signal, 400, 200, 200, false}, [](u32 x, u32) { return x % 2 == 0 ? Color{2.4, 1.2, 0.6} : Color{0, 0.5, 1}; });
        CHECK(std::abs(colors[0][1] / colors[0][0] - std::pow(0.5, 2.2)) < 0.01 && std::abs(colors[0][2] / colors[0][0] - std::pow(0.25, 2.2)) < 0.01 && colors[0][0] < 404);
        CHECK(std::abs(colors[1][2] - 200) < 4 && std::abs(colors[1][1] - 200 * std::pow(0.5, 2.2)) < 1 && std::abs(colors[1][0]) < 1);
        // A picture much larger than the window, which has another shape
        const auto small = show({64, 36}, {20, 9}, {signal, 1000, 100, 50, false}, [](u32, u32) { return Color{1, 1, 1}; });
        for (u32 i = 0; i < small.size(); ++i) CHECK(std::abs(small[i][0] - (i % 20 < 2 || i % 20 >= 18 ? 0 : 100)) < 1.5);
    }
    vk.wait_idle();
    output.stop();
    memory.shutdown(dev);
}

void test_vk_headless_context() {
    b2::gfx::VkContext vk;
    b2::gfx::VkContextConfig cfg{};
    cfg.headless = true;
    cfg.enable_validation = true;
    std::string err;
    const bool ok = vk.init(cfg, err);
    if (!ok) {
        std::fprintf(stderr, "VkContext::init failed: %s\n", err.c_str());
    }
    CHECK(ok);
    CHECK(vk.device() != VK_NULL_HANDLE);
    CHECK(!vk.device_name().empty());
    if (ok) {
        test_maxwell_shader_compiler(vk);
        test_maxwell_sync_control_flow(vk);
        test_maxwell_sync_limit(vk);
        test_maxwell_fmul_scale(vk);
        test_maxwell_constant_table(vk);
        test_maxwell_quad(vk);
        test_maxwell_discard(vk);
        test_maxwell_predicate_logic(vk);
        test_maxwell_texture_reads(vk);
        test_sharper_textures(vk);
        test_clean_shadows(vk);
        test_shade_before_fog(vk);
        test_ambient_occlusion(vk);
        test_host_memory_import(vk);
        test_shader_parts_shared_wait();
        test_shader_parts(vk);
        test_image_memory(vk);
        test_image_memory_of_a_full_card(vk);
        test_texture_decoder(vk);
        test_larger_pictures(vk);
        test_light_of_draws(vk);
        test_light_of_scene(vk);
        test_light_output(vk);
        test_button_icons();
    }
    vk.shutdown();
    CHECK(!ok || b2::gfx::check_this_pc().empty());  // The installer agrees with the game
}

void run_shader_dir_validation(const char* dir_path, const char* out_spv_dir) {
    namespace fs = std::filesystem;
    b2::gfx::VkContext vk;
    b2::gfx::VkContextConfig cfg{};
    cfg.headless = true;
    cfg.enable_validation = true;
    std::string err;
    if (!vk.init(cfg, err)) {
        std::fprintf(stderr, "VkContext init failed: %s\n", err.c_str());
        ++g_fails;
        return;
    }
    if (out_spv_dir && *out_spv_dir) fs::create_directories(out_spv_dir);

    int count = 0;
    for (const auto& entry : fs::directory_iterator(dir_path)) {
        const std::string name = entry.path().filename().string();
        if (name.size() < 9 || name.substr(name.size() - 9) != ".ctrl.bin") continue;
        const std::string stem = name.substr(0, name.size() - 9);
        const fs::path code_path = entry.path().parent_path() / (stem + ".code.bin");
        if (!fs::exists(code_path)) continue;

        auto read_all = [](const fs::path& p) {
            std::ifstream f(p, std::ios::binary);
            return std::vector<b2::u8>(std::istreambuf_iterator<char>(f), {});
        };
        const auto ctrl = read_all(entry.path());
        const auto gpu = read_all(code_path);

        b2::gfx::CompiledShader cs;
        std::string cerr;
        const bool ok = b2::gfx::compile_maxwell_to_spirv(ctrl.data(), ctrl.size(), gpu.data(), gpu.size(), cs, cerr);
        CHECK(ok);
        CHECK(cs.num_unsupported == 0);
        if (ok) {
            VkShaderModuleCreateInfo smci{};
            smci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
            smci.codeSize = cs.spirv.size() * sizeof(b2::u32);
            smci.pCode = cs.spirv.data();
            VkShaderModule mod = VK_NULL_HANDLE;
            const VkResult r = vkCreateShaderModule(vk.device(), &smci, nullptr, &mod);
            CHECK(r == VK_SUCCESS);
            if (mod != VK_NULL_HANDLE) vkDestroyShaderModule(vk.device(), mod, nullptr);

            if (out_spv_dir && *out_spv_dir) {
                const fs::path spv_path = fs::path(out_spv_dir) / (stem + ".spv");
                std::ofstream out(spv_path, std::ios::binary);
                out.write(reinterpret_cast<const char*>(cs.spirv.data()),
                          static_cast<std::streamsize>(cs.spirv.size() * sizeof(b2::u32)));
            }
            std::printf("  [shader] %s: stage=%u insns=%u unsup=%u cbufs=0x%X tex=%u spv_words=%zu vk=%d\n",
                        stem.c_str(), static_cast<unsigned>(cs.stage), cs.num_insns, cs.num_unsupported,
                        cs.cbuf_mask, cs.tex_used, cs.spirv.size(), static_cast<int>(r));
        } else {
            std::fprintf(stderr, "  [shader] %s FAILED: %s\n", stem.c_str(), cerr.c_str());
        }
        ++count;
    }
    CHECK(count > 0);
    vk.shutdown();
}

// A card with just what the game needs
b2::gfx::GpuCaps modest_gpu() {
    b2::gfx::GpuCaps gpu;
    std::strcpy(gpu.props.deviceName, "Modest Card");
    gpu.props.apiVersion = VK_API_VERSION_1_3;
    gpu.props.deviceType = VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
    gpu.props.limits.maxPerStageDescriptorUniformBuffers = 15;
    gpu.props.limits.maxUniformBufferRange = 65536;
    gpu.props12.maxPerStageDescriptorUpdateAfterBindUniformBuffers = 15;
    gpu.props12.maxPerStageDescriptorUpdateAfterBindSampledImages = 65536;
    gpu.props12.maxDescriptorSetUpdateAfterBindSampledImages = 65536;
    gpu.props12.maxPerStageDescriptorUpdateAfterBindSamplers = 4096;
    gpu.props12.maxDescriptorSetUpdateAfterBindSamplers = 4096;
    gpu.features = b2::gfx::enabled_features(gpu);
    gpu.features12 = b2::gfx::enabled_features12();
    gpu.features13 = b2::gfx::enabled_features13();
    return gpu;
}

void test_picture_scale() {
    using namespace b2::gfx;
    const PictureScale original;
    CHECK(original.factor() == 1.0f && original.edge_x(1279) == 1279 && original.game_samples(12345) == 12345);
    CHECK(original.edge_x(1LL << 40) == 0x7FFFFFFF);
    CHECK(!original.wide() && original.middle() == 0 && original.wider() == 1);
    constexpr b2::u64 kGiB = 1ULL << 30;
    const auto size = [](b2::u32 height, PictureShape shape = {}) { return largest_internal_size(height, shape, 16384, 24 * kGiB); };
    CHECK(size(720) == original);
    for (const PictureShape shape : {PictureShape{16, 9}, {64, 27}, {3440, 1440}, {32, 9}}) {
        for (const b2::u32 height : {720u, 1080u, 1440u, 1620u, 2160u, 2880u, 3240u, 4320u}) {
            const PictureScale s = size(height, shape);
            CHECK(s.height == height && s.wide() == (shape.width != 16) && s.wide() == (s.wider() > 1.3f));
            CHECK(std::abs(static_cast<double>(s.width) - static_cast<double>(height) * shape.width / shape.height) <= 0.5);
            CHECK(s.edge_x(0) == 0 && s.edge_x(1280) == static_cast<b2::i32>(s.width) && s.edge_y(720) == static_cast<b2::i32>(height));
            for (int x = 0; x < 1280; ++x) CHECK(s.edge_x(x + 1) > s.edge_x(x));  // No pixel of the game disappears
            CHECK(s.game_samples(0) == 0 && s.game_samples(1) == 1);
            CHECK(s.game_samples(static_cast<b2::u64>(s.width) * s.height) == 1280u * 720u);
            CHECK(std::abs(s.middle() * 2 + 1280 * s.factor() - static_cast<float>(s.width)) < 0.01f);  // The same on both sides
        }
    }
    // The shadows only grow by whole numbers, so that every point of the game becomes a square of equal ones
    for (b2::i32 times = 2; times <= 8; ++times) {
        const PictureScale s{kGameWidth * static_cast<b2::u32>(times), kGameHeight * static_cast<b2::u32>(times)};
        for (const b2::i32 at : {0, 1, 1023, 1024, 2047, 2048}) CHECK(s.edge_x(at) == at * times && s.edge_y(at) == at * times);
        CHECK(s.factor() == static_cast<float>(times) && !s.wide());
    }

    CHECK(largest_internal_size(4320, {}, 16384, 4 * kGiB).height == 4320);
    CHECK(largest_internal_size(4320, {}, 4096, 24 * kGiB).height == 2304);  // The least that Vulkan asks for: 4096 points
    CHECK(largest_internal_size(4320, {32, 9}, 4096, 24 * kGiB) == (PictureScale{4096, 1152}));
    const PictureScale small = largest_internal_size(4320, {}, 16384, 2 * kGiB);
    CHECK(small.height > 2880 && small.height < 3240 && !small.wide());
    CHECK(largest_internal_size(4320, {64, 27}, 16384, 2 * kGiB).height < small.height);
    // With HDR there is more to keep, and with the light of the 3D scene even more
    const auto with = [](bool hdr, bool scene_light, b2::u64 memory) {
        return largest_internal_size(4320, {}, 16384, memory, screen_pictures(hdr, scene_light)).height;
    };
    CHECK(with(false, false, 2 * kGiB) == small.height && with(false, true, 2 * kGiB) == small.height);
    CHECK(with(true, false, 2 * kGiB) < small.height && with(true, true, 2 * kGiB) < with(true, false, 2 * kGiB));
    CHECK(with(true, true, 2 * kGiB) >= 2160 && with(true, true, 4 * kGiB) >= 2880 && with(true, true, 8 * kGiB) == 4320);
    CHECK(largest_internal_size(4320, {}, 16384, 0) == original);
    CHECK(largest_internal_size(4320, {32, 9}, 16384, 0) == (PictureScale{2560, 720}));

    const auto shape = [](b2::u32 w, b2::u32 h) { const PictureShape s = shape_of_screen(w, h); return static_cast<double>(s.width) / s.height; };
    for (const auto [w, h] : {std::pair{1280u, 720u}, {1366u, 768u}, {1920u, 1200u}, {1024u, 768u}, {0u, 0u}}) CHECK(shape(w, h) == 16.0 / 9.0);
    CHECK(shape(3440, 1440) == 3440.0 / 1440.0 && shape(5120, 1440) == 32.0 / 9.0 && shape(7680, 1080) == 32.0 / 9.0);
}

void test_gpu_caps() {
    using namespace b2::gfx;
    const GpuCaps modest = modest_gpu();
    CHECK(gpu_problem(modest).empty());
    CHECK(modest.features.textureCompressionBC && !modest.features.depthBounds);

    // What a card lacks and the game can do without is not turned on, and the rest is
    GpuCaps gpu = modest;
    gpu.features.depthBounds = VK_TRUE;
    gpu.features.shaderFloat64 = VK_TRUE;
    CHECK(enabled_features(gpu).depthBounds && !enabled_features(gpu).samplerAnisotropy && !enabled_features(gpu).shaderFloat64);

    gpu = modest;
    gpu.features.textureCompressionBC = VK_FALSE;
    gpu.features13.dynamicRendering = VK_FALSE;
    CHECK(gpu_problem(gpu).find("textureCompressionBC, dynamicRendering") != std::string::npos);

    gpu = modest;
    gpu.props.limits.maxPerStageDescriptorUniformBuffers = 12;
    CHECK(gpu_problem(gpu).find("maxPerStageDescriptorUniformBuffers 15") != std::string::npos);

    gpu = modest;
    gpu.shows_window = false;
    CHECK(gpu_problem(gpu).find("window") != std::string::npos);

    GpuCaps old_card;
    std::strcpy(old_card.props.deviceName, "Old Card");
    old_card.props.apiVersion = VK_MAKE_API_VERSION(0, 1, 2, 175);
    CHECK(gpu_problem(old_card).find("Vulkan 1.2") != std::string::npos);

    GpuCaps discrete = modest, over_d3d12 = modest, processor = modest;
    discrete.props.deviceType = VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
    over_d3d12.props.deviceType = VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
    over_d3d12.props12.driverID = VK_DRIVER_ID_MESA_DOZEN;
    processor.props.deviceType = VK_PHYSICAL_DEVICE_TYPE_CPU;
    CHECK(gpu_score(discrete) > gpu_score(modest) && gpu_score(modest) > gpu_score(over_d3d12) &&
          gpu_score(over_d3d12) > gpu_score(processor) && gpu_score(processor) >= 0);

    const std::string message = no_gpu_message({old_card, gpu});
    CHECK(message.find("Old Card: its driver has Vulkan 1.2") != std::string::npos);
    CHECK(message.find("Modest Card: it cannot draw") != std::string::npos);
    CHECK(no_gpu_message({}).find("no Vulkan driver") != std::string::npos);
}

// A turn around the vertical axis and a place, as the rows of a matrix
std::array<float, 16> placed(float degrees, float x, float y, float z) {
    const float a = degrees * 3.14159265f / 180.0f;
    return {std::cos(a), 0, std::sin(a), x, 0, 1, 0, y, -std::sin(a), 0, std::cos(a), z, 0, 0, 0, 1};
}

void test_picture_motion() {
    using b2::gfx::PictureMotion;
    using b2::gfx::PictureValues;
    constexpr b2::u32 kCamera = 3, kObject = 4, kColour = 5, kFloats = 20;
    struct Thing {
        b2::u64 kind, mesh;
        std::array<float, 16> matrix;
        std::array<float, 4> colour{1, 1, 1, 1};
        std::array<float, 4> unread{};
        bool stay = false;
    };
    // Each thing has its matrix, a row that its shader does not read, and a colour of which it does not read the last value. The
    // place of its values changes with `base`.
    const auto picture = [&](const std::array<float, 16>& camera, const std::vector<Thing>& things, b2::u64 base) {
        PictureValues p;
        PictureValues::Bound bound;
        const auto bytes = [](const auto& a) { return reinterpret_cast<const b2::u8*>(a.data()); };
        bound.bank[0][kCamera] = p.add_values(base, bytes(camera), 64, false);
        CHECK(p.add_values(base, bytes(camera), 64, false) == bound.bank[0][kCamera]);
        PictureValues::Reads vertex{}, fragment{};
        vertex[kCamera] = vertex[kObject] = {0xF, 0xF, 0xF, 0xF};
        fragment[kColour] = {1, 1, 1, 0};
        for (const Thing& t : things) {
            base += 256;
            std::array<float, kFloats> values;
            std::copy(t.matrix.begin(), t.matrix.end(), values.begin());
            std::copy(t.unread.begin(), t.unread.end(), values.begin() + 16);
            bound.bank[0][kObject] = p.add_values(base, bytes(values), sizeof(values), t.stay);
            base += 256;
            bound.bank[1][kColour] = p.add_values(base, bytes(t.colour), 16, false);
            p.add_draw(t.kind, t.mesh, false, bound, vertex, fragment);
        }
        return p;
    };
    const auto at_moment = [](const PictureMotion& m, b2::u64 place, float moment) {
        std::vector<b2::u8> all(m.bytes());
        m.write(moment, all.data());
        for (const auto& b : m.blocks()) {
            if (b.place != place) continue;
            std::vector<float> values(b.size / 4);
            std::memcpy(values.data(), all.data() + b.offset, b.size);
            return values;
        }
        return std::vector<float>{};
    };
    const auto near = [](float a, float b) { return std::abs(a - b) < 1e-4f; };
    const auto camera = placed(30, 1, 2, 3);
    PictureMotion m;

    // Three equal things that move, given in another order in the second picture and one of them from other memory
    const std::array<float, 4> red{1, 0, 0, 1}, blue{0, 0, 1, 1}, noise{4, 5, 6, 7};
    const auto before = picture(camera, {{7, 1, placed(0, 0, 0, 0), red}, {7, 1, placed(0, 10, 0, 0)}, {7, 2, placed(0, 20, 0, 0)}}, 0);
    const auto now = picture(camera, {{7, 1, placed(0, 10.5f, 0, 0), blue}, {7, 1, placed(0, 0.5f, 0, 0), red, noise}, {7, 9, placed(10, 20, 1, 0)}}, 65536);
    CHECK(m.match(before, now));
    CHECK(m.blocks().size() == 3 && m.bytes() == 3 * kFloats * 4);  // Neither the camera nor any colour
    const auto first = at_moment(m, 65536 + 256, 0.5f), second = at_moment(m, 65536 + 3 * 256, 0.25f), third = at_moment(m, 65536 + 5 * 256, 0.0f);
    CHECK(first.size() == kFloats && near(first[3], 10.25f));
    CHECK(second.size() == kFloats && near(second[3], 0.125f) && second[16] == 4 && second[19] == 7);
    CHECK(third.size() == kFloats && near(third[0], 1) && near(third[2], 0) && near(third[7], 0) && near(third[3], 20));
    const auto end = at_moment(m, 65536 + 5 * 256, 1.0f);
    const auto exact = placed(10, 20, 1, 0);
    CHECK(end.size() == kFloats && std::equal(exact.begin(), exact.end(), end.begin()));

    // The camera moves, or it goes elsewhere
    const auto still = std::vector<Thing>{{7, 1, placed(0, 0, 0, 0)}};
    CHECK(!m.match(picture(camera, still, 0), picture(camera, still, 65536)) && m.blocks().empty());
    CHECK(m.match(picture(camera, still, 0), picture(placed(34, 1, 2, 3), still, 65536)) && m.blocks().size() == 1 && m.blocks()[0].place == 65536);
    CHECK(!m.match(picture(camera, still, 0), picture(placed(45, 1, 2, 3), still, 65536)));
    CHECK(!m.match(picture(camera, still, 0), picture(placed(30, 1, 2, 9), still, 65536)));
    CHECK(!m.match(PictureValues{}, picture(camera, still, 0)));

    // What has nothing between: it was somewhere else, it belongs to the interface, it is not a matrix, it is new
    CHECK(!m.match(picture(camera, still, 0), picture(camera, {{7, 1, placed(0, 30, 0, 0)}}, 65536)));
    CHECK(!m.match(picture(camera, still, 0), picture(camera, {{7, 1, placed(90, 0, 0, 0)}}, 65536)));
    CHECK(!m.match(picture(camera, {{7, 1, placed(0, 0, 0, 0), red, {}, true}}, 0), picture(camera, {{7, 1, placed(0, 1, 0, 0), red, {}, true}}, 65536)));
    const std::array<float, 16> numbers{1, 1, 0, 3, 1, 1.1f, 0, 0, 5, 5, 5, 0, 0, 0, 2, 0};
    auto more = numbers;
    more[3] = 4;
    CHECK(!m.match(picture(camera, {{7, 1, numbers}}, 0), picture(camera, {{7, 1, more}}, 65536)));
    CHECK(!m.match(picture(camera, still, 0), picture(camera, {{8, 1, placed(0, 1, 0, 0)}}, 65536)));

    // Of equal things in a row, those that stay are still, whatever comes into view first or leaves
    const auto row = [](std::initializer_list<float> places) {
        std::vector<Thing> things;
        for (const float x : places) things.push_back({7, 1, placed(0, x, 0, 0)});
        return things;
    };
    CHECK(!m.match(picture(camera, row({0, 2, 4}), 0), picture(camera, row({-2, 0, 2, 4}), 65536)));
    CHECK(!m.match(picture(camera, row({0, 2, 4, 6}), 0), picture(camera, row({-2, 0, 2, 4}), 65536)));
    CHECK(m.match(picture(camera, row({0, 2, 4, 6}), 0), picture(camera, row({-2, 0.1f, 2.1f, 4.1f}), 65536)) && m.blocks().size() == 3);
    CHECK(!m.match(picture(camera, {{7, 1, placed(0, 0, 0, 0)}, {7, 2, placed(0, 5, 0, 0)}}, 0),
                   picture(camera, {{7, 3, placed(0, 1, 0, 0)}, {7, 1, placed(0, 0, 0, 0)}}, 65536)));

    // Whatever is in a value that their shaders do not read, or in one that is no place and jumps: it can look like another one's
    for (const auto& [value, gap] : {std::pair(3, 0.01f), std::pair(0, 2.0f)}) {
        const auto webs = [&](float x, float first, float second) {
            std::vector<Thing> things{{7, 1, placed(0, x, 0, 0)}, {7, 1, placed(0, x + gap, 0, 0)}};
            things[0].colour[value] = first;
            things[1].colour[value] = second;
            return things;
        };
        CHECK(!m.match(picture(camera, webs(0, 0, 640), 0), picture(camera, webs(0, 640, 0), 65536)));
        CHECK(m.match(picture(camera, webs(0, 0, 640), 0), picture(camera, webs(gap / 10, 640, 0), 65536)) && m.blocks().size() == 2);
        const auto v = at_moment(m, 65536 + 256, 0.0f);
        CHECK(v.size() == kFloats && near(v[3], 0));
    }

    // The same when all are given as the camera sees them, and it turns by as much as there is from one to the next
    for (const auto& [first_turn, second_turn] : {std::pair(30.0f, 34.0f), std::pair(34.0f, 30.0f)}) {
        const auto seen = [](float turn, float x) {
            auto view = placed(turn, 1, 2, 3);
            const auto middle = placed(32, 0, 0, 0);
            const float place[] = {57 * middle[8] + x * middle[0], 57 * middle[10] + x * middle[2]};
            for (b2::u32 r = 0; r < 12; r += 4) view[r + 3] += view[r] * place[0] + view[r + 2] * place[1];
            return view;
        };
        for (const float side : {4.0f, -4.0f}) {
            std::vector<Thing> were, are{{7, 1, seen(second_turn, 3 * side)}};
            for (int i = -2; i <= 2; ++i) were.push_back({7, 1, seen(first_turn, static_cast<float>(i) * side)});
            for (int i = -1; i <= 2; ++i) are.push_back({7, 1, seen(second_turn, static_cast<float>(i) * side)});
            CHECK(m.match(picture(placed(first_turn, 1, 2, 3), were, 0), picture(placed(second_turn, 1, 2, 3), are, 65536)));
            CHECK(m.blocks().size() == 5);  // The camera and four of them
            for (b2::u32 i = 1; i < are.size(); ++i) {
                const auto v = at_moment(m, 65536 + 256 * (2 * i + 1), 0.0f);
                CHECK(v.size() == kFloats && near(v[3], were[i].matrix[3]) && near(v[11], were[i].matrix[11]));
            }
        }
    }

    // After a cut, nothing goes from the first picture to the second one, and then all goes on
    const auto cut = picture(placed(90, 1, 2, 3), row({0}), 65536), next = picture(placed(90, 1, 2, 3), row({0.1f}), 0),
               then = picture(placed(90, 1, 2, 3), row({0.2f}), 65536);
    CHECK(!m.match(picture(camera, still, 0), cut) && !m.match(cut, next) && m.match(next, then));

    // Used again after another picture
    PictureValues again = now;
    again.clear();
    CHECK(!m.match(before, again));
}

// The bones of a character, in a list, and the rectangles of the effects
// What the light sees changes in each step with the camera. The things that make a shadow and those that get it have to use the
// same values in the pictures between, or everything is in its own shadow for a moment.
void test_picture_motion_of_light() {
    using b2::gfx::PictureMotion;
    using b2::gfx::PictureValues;
    constexpr b2::u32 kCamera = 3, kLight = 9, kShadow = 13, kRows = 16;
    using Row = std::array<float, 4>;
    using Values = std::array<Row, kRows>;
    const auto turned = [](const std::array<float, 16>& m, const Row& v) {
        Row out{0, 0, 0, v[3]};
        for (b2::u32 r = 0; r < 3; ++r) out[r] = m[r * 4] * v[0] + m[r * 4 + 1] * v[1] + m[r * 4 + 2] * v[2];
        return out;
    };
    const Row sun{0.7071f, -0.7053f, 0.0506f, 1}, last{0, 0, 0, 1};
    // Before the matrix of each half of the shadow picture is a row with other numbers: the first one has the margins
    const auto half = [](Values& v, b2::u32 row, float size, float depth, float place) {
        v[row] = {-0.0715f * size, 0, 0.9974f * size, 17 + place};
        v[row + 1] = {0.7035f * size * 0.6f, 0.7089f * size * 0.6f, 0.0504f * size * 0.6f, -14 + place};
        v[row + 2] = {0.7071f * size * 0.12f, -0.7053f * size * 0.12f, 0.0507f * size * 0.12f, depth};
    };
    const Row margins{1.0f, 0.0009f, 0.0012f, 13.3333f};
    struct Step {
        float degrees, near_size, near_depth, far_size, far_depth, colour;
    };
    enum : b2::u64 { kCameraAt = 0, kNearAt = 256, kFarAt = 512, kGetsAt = 768, kLightAt = 1024 };
    const auto picture = [&](const Step& s, b2::u64 base) {
        PictureValues p;
        const auto camera = placed(s.degrees, 1, 2, 3);
        Values near_half{}, far_half{}, both{}, light{};
        near_half[0] = far_half[0] = both[0] = margins;
        near_half[4] = far_half[4] = both[4] = both[8] = last;
        half(near_half, 1, s.near_size, s.near_depth, s.degrees * 0.1f);
        half(far_half, 1, s.far_size, s.far_depth, s.degrees * 0.02f);
        std::copy_n(near_half.begin() + 1, 3, both.begin() + 1);
        std::copy_n(far_half.begin() + 1, 3, both.begin() + 5);
        light[0] = {0.0012f, 700.924f, 0, 0};
        light[1] = {0.4131f, 0.4465f, s.colour, 2};
        light[2] = turned(camera, sun);
        light[3] = light[4] = last;
        const auto add = [&](b2::u64 place, const auto& a) { return p.add_values(base + place, reinterpret_cast<const b2::u8*>(a.data()), sizeof(a), false); };
        const b2::u32 seen = add(kCameraAt, camera);
        const auto rows = [](b2::u64 n) { return std::array<b2::u64, 4>{(1ull << n) - 1, (1ull << n) - 1, (1ull << n) - 1, (1ull << n) - 1}; };
        for (const auto& [kind, place, values] : {std::tuple{1, kNearAt, &near_half}, std::tuple{2, kFarAt, &far_half}}) {
            PictureValues::Bound bound;
            PictureValues::Reads vertex{};
            bound.bank[0][kShadow] = add(place, *values);
            vertex[kShadow] = rows(5);
            p.add_draw(kind, 1, false, bound, vertex, {});
        }
        PictureValues::Bound bound;
        PictureValues::Reads vertex{};
        bound.bank[0][kCamera] = seen;
        bound.bank[0][kShadow] = add(kGetsAt, both);
        bound.bank[0][kLight] = add(kLightAt, light);
        vertex[kCamera] = rows(4);
        vertex[kShadow] = rows(9);
        vertex[kLight] = rows(5);
        p.add_draw(3, 1, false, bound, vertex, {});
        return p;
    };
    for (int degrees = 1; degrees < 360; degrees += 7) {  // A camera at 0 degrees looks like no camera
        const float d = static_cast<float>(degrees);
        const Step before{d, 0.1027f, -2.6634f, 0.0170f, -1.3065f, 0.462f}, now{d + 3, 0.1066f, -2.6360f, 0.0177f, -1.2690f, 0.463f};
        const PictureValues a = picture(before, 0), b = picture(now, 65536);
        PictureMotion m;
        CHECK(m.match(a, b));
        std::vector<b2::u8> all(m.bytes());
        constexpr float kMoment = 0.25f;
        m.write(kMoment, all.data());
        const auto rows_of = [&](b2::u64 place) {
            Values v{};
            for (const auto& block : m.blocks()) {
                if (block.place == 65536 + place && block.size == sizeof(v)) std::memcpy(v.data(), all.data() + block.offset, sizeof(v));
            }
            return v;
        };
        const Values near_half = rows_of(kNearAt), far_half = rows_of(kFarAt), both = rows_of(kGetsAt), light = rows_of(kLightAt);
        CHECK(near_half[0] == margins && both[0] == margins);
        for (b2::u32 r = 1; r < 4; ++r) CHECK(near_half[r] == both[r] && far_half[r] == both[r + 4]);
        const auto between = [](float from, float to, float value) { return std::abs(from + (to - from) * kMoment - value) < 1e-5f; };
        CHECK(between(before.near_depth, now.near_depth, near_half[3][3]) && between(before.far_depth, now.far_depth, far_half[3][3]));
        const Row was = turned(placed(before.degrees, 0, 0, 0), sun), is = turned(placed(now.degrees, 0, 0, 0), sun);
        for (b2::u32 c = 0; c < 3; ++c) CHECK(between(was[c], is[c], light[2][c]));
        CHECK(light[0][1] == 700.924f && light[2][3] == 1.0f);
    }

    // The time of an effect before what the camera sees is no part of it, also when the camera looks along an axis
    for (const float degrees : {-2.9f, -1.5f, 5.0f, 60.0f, 87.1f}) {
        const auto effect = [&](float turn, float time, b2::u64 base) {
            PictureValues p;
            PictureValues::Bound bound;
            PictureValues::Reads vertex{};
            const auto camera = placed(turn, 11.8f, 1.7f, -39.1f);
            Values v{};
            v[0] = {0, time, 0, 0};
            v[1] = {0, 0, 0.17f, 1};
            for (b2::u32 r = 0; r < 4; ++r) std::copy_n(camera.begin() + r * 4, 4, v[r + 2].begin());
            bound.bank[0][kCamera] = p.add_values(base, reinterpret_cast<const b2::u8*>(camera.data()), 64, false);
            bound.bank[0][7] = p.add_values(base + 256, reinterpret_cast<const b2::u8*>(v.data()), sizeof(v), false);
            vertex[kCamera] = {0xF, 0xF, 0xF, 0xF};
            vertex[7] = {0x3F, 0x3F, 0x3F, 0x3F};
            p.add_draw(5, 1, false, bound, vertex, {});
            return p;
        };
        const PictureValues a = effect(degrees, 0.17f, 0), b = effect(degrees + 3, 0.171f, 65536);
        PictureMotion m;
        CHECK(m.match(a, b) && m.blocks().size() == 2);
        std::vector<b2::u8> all(m.bytes());
        m.write(0.5f, all.data());
        std::array<float, 16> camera{};
        Values v{};
        for (const auto& block : m.blocks()) std::memcpy(block.place == 65536 ? camera.data() : v[0].data(), all.data() + block.offset, block.size);
        CHECK(v[0][1] == 0.171f);
        for (b2::u32 r = 0; r < 4; ++r) CHECK(std::equal(v[r + 2].begin(), v[r + 2].end(), camera.begin() + r * 4));
    }

    // A light that turns by itself has nothing between, like all that is not a matrix
    Values lamp{};
    const auto one = [&](const Row& way, float degrees, b2::u64 base) {
        PictureValues p;
        PictureValues::Bound bound;
        PictureValues::Reads vertex{};
        const auto camera = placed(degrees, 1, 2, 3);
        lamp[0] = way;
        bound.bank[0][kCamera] = p.add_values(base, reinterpret_cast<const b2::u8*>(camera.data()), 64, false);
        bound.bank[0][kLight] = p.add_values(base + 256, reinterpret_cast<const b2::u8*>(lamp.data()), sizeof(lamp), false);
        vertex[kCamera] = {0xF, 0xF, 0xF, 0xF};
        vertex[kLight] = {1, 1, 1, 1};
        p.add_draw(4, 1, false, bound, vertex, {});
        return p;
    };
    PictureMotion m;
    CHECK(m.match(one({1, 0, 0, 1}, 10, 0), one({0, 1, 0, 1}, 13, 65536)) && m.blocks().size() == 1 && m.blocks()[0].place == 65536);
}

// The camera flies, and most of what is seen goes with it
void test_picture_motion_in_flight() {
    using b2::gfx::PictureMotion;
    using b2::gfx::PictureValues;
    constexpr b2::u32 kCamera = 4, kBones = 5, kPlace = 6, kEffect = 7;
    enum : b2::u64 { kCameraAt = 0, kEffectAt = 256, kRunnerAt = 512, kHouseAt = 1024, kMarkAt = 1536, kNewAt = 2048, kStoneAt = 2560, kPairAt = 4096 };
    using Matrix = std::array<float, 16>;
    using Place = std::array<float, 3>;
    // What a camera sees from a place
    const auto seen_from = [](float degrees, const Place& at) {
        Matrix m = placed(degrees, 0, 0, 0);
        for (b2::u32 r = 0; r < 12; r += 4) m[r + 3] = -(m[r] * at[0] + m[r + 1] * at[1] + m[r + 2] * at[2]);
        return m;
    };
    // Someone 1 m from the camera, a house, a flat mark on the ground, and flames with their own matrix of the camera. `fresh`
    // is one that is not in the picture before. A stone flies the other way, too far in a step to be followed. Two pairs of equal
    // things are 10 m from each other, where the camera goes.
    const auto picture = [&](float degrees, const Place& at, b2::u64 fresh, b2::u64 base, b2::u64 houses = 1) {
        PictureValues p;
        const Matrix camera = seen_from(degrees, at);
        PictureValues::Reads vertex{};
        vertex[kCamera].fill(0xF);
        vertex[kEffect].fill(0xF);
        vertex[kBones].fill(~0ull);
        PictureValues::Bound scene, effect;
        scene.bank[0][kCamera] = p.add_values(base + kCameraAt, reinterpret_cast<const b2::u8*>(camera.data()), 64, false);
        effect.bank[0][kEffect] = p.add_values(base + kEffectAt, reinterpret_cast<const b2::u8*>(camera.data()), 64, false);
        p.add_draw(9, 9, false, effect, vertex, {});
        const Matrix runner = placed(20, at[0], at[1], at[2] + 1), house = placed(0, 130, 0, 40);
        const Matrix stone = placed(0, 700 - 4 * at[0], 60, 0);
        Matrix mark = placed(0, at[0], at[1] - 1, at[2] + 1);
        mark[5] = 0;  // As flat as the ground
        for (const auto& [kind, place, matrix] : {std::tuple{b2::u64{1}, kRunnerAt, &runner}, std::tuple{b2::u64{2}, kHouseAt, &house},
                                                  std::tuple{b2::u64{3}, kMarkAt, &std::as_const(mark)}, std::tuple{b2::u64{4} + fresh, kNewAt, &runner},
                                                  std::tuple{b2::u64{8}, kStoneAt, &stone}}) {
            std::array<float, 64> list{};
            std::copy_n(matrix->begin(), 12, list.begin());
            scene.bank[0][kBones] = p.add_values(base + place, reinterpret_cast<const b2::u8*>(list.data()), sizeof(list), false);
            p.add_draw(kind, 1, false, scene, vertex, {});
        }
        for (b2::u64 i = 1; i < houses; ++i) {  // Passed by, like the first one
            const Matrix other = placed(0, 130, 0, 40 + 20 * static_cast<float>(i));
            std::array<float, 64> list{};
            std::copy_n(other.begin(), 12, list.begin());
            scene.bank[0][kBones] = p.add_values(base + 8192 + i * 512, reinterpret_cast<const b2::u8*>(list.data()), sizeof(list), false);
            p.add_draw(30 + i, 1, false, scene, vertex, {});
        }
        for (b2::u64 i = 0; i < 4; ++i) {
            const bool list = i < 2;
            const float far = i % 2 == 0 ? 0.0f : 10.0f;
            const Matrix one = placed(0, at[0] + 0.8f * far, at[1], at[2] - 0.6f * far);
            std::array<float, 64> values{};
            std::copy_n(one.begin(), 12, values.begin());
            PictureValues::Bound bound = scene;
            PictureValues::Reads reads = vertex;
            bound.bank[0][kBones] = PictureValues::kNone;
            reads[kPlace].fill(7);
            bound.bank[0][list ? kBones : kPlace] = p.add_values(base + kPairAt + i * 512, reinterpret_cast<const b2::u8*>(values.data()), sizeof(values), false);
            p.add_draw(list ? 20 : 21, 1, false, bound, reads, {});
        }
        return p;
    };
    const auto at_step = [](float s) { return Place{100 + 12 * s, 5, -9 * s}; };  // 15 m each
    const auto close = [](float a, float b) { return std::abs(a - b) < 1e-3f; };
    PictureMotion m;
    const PictureValues first = picture(30, at_step(0), 0, 0), second = picture(31, at_step(1), 1, 65536), third = picture(32, at_step(2), 2, 0);
    CHECK(!m.match(first, second));  // It can be a cut
    CHECK(m.match(second, third));   // It was none
    for (const float moment : {0.25f, 0.5f, 1.0f}) {
        std::vector<b2::u8> all(m.bytes());
        m.write(moment, all.data());
        const auto matrix_at = [&](b2::u64 place) {
            Matrix v{};
            for (const auto& block : m.blocks()) {
                if (block.place == place) std::memcpy(v.data(), all.data() + block.offset, sizeof(v));
            }
            return v;
        };
        const Matrix camera = matrix_at(kCameraAt), runner = matrix_at(kRunnerAt), mark = matrix_at(kMarkAt), fresh = matrix_at(kNewAt);
        // Who goes with the camera is seen between where they were seen before and where they are seen now, not some centimetres away
        const auto seen = [](const Matrix& view, float x, float y, float z, b2::u32 r) {
            return view[r * 4] * x + view[r * 4 + 1] * y + view[r * 4 + 2] * z + view[r * 4 + 3];
        };
        const Place was = at_step(1), is = at_step(2);
        for (b2::u32 r = 0; r < 3; ++r) {
            const float before = seen(seen_from(31, was), was[0], was[1], was[2] + 1, r);
            const float now = seen(seen_from(32, is), is[0], is[1], is[2] + 1, r);
            CHECK(close(seen(camera, runner[3], runner[7], runner[11], r), before + (now - before) * moment));
        }
        for (const Matrix* v : {&runner, &mark, &fresh}) CHECK(close((*v)[3], was[0] + 12 * moment));
        CHECK(close(matrix_at(kStoneAt)[3], 700 - 4 * is[0] - 12 * (1 - moment)));  // It stays there on the screen
        for (b2::u64 i = 0; i < 4; ++i) CHECK(close(matrix_at(kPairAt + i * 512)[3], was[0] + (i % 2 == 0 ? 0 : 8) + 12 * moment));
        CHECK(std::ranges::none_of(m.blocks(), [](const auto& block) { return block.place == kHouseAt || block.place == kEffectAt; }));
    }

    // When most of it is passed by, what has just come into view stays in the world, and the flames too
    const PictureValues road = picture(31, at_step(1), 1, 65536, 9), road_on = picture(32, at_step(2), 2, 0, 9);
    CHECK(!m.match(picture(30, at_step(0), 0, 0, 9), road) && m.match(road, road_on));
    CHECK(std::ranges::none_of(m.blocks(), [](const auto& block) { return block.place == kNewAt; }));
    CHECK(std::ranges::any_of(m.blocks(), [](const auto& block) { return block.place == kEffectAt; }));

    // It is put elsewhere: it goes another way, or much further
    CHECK(!m.match(third, picture(33, {at_step(2)[0], 5, at_step(2)[2] + 15}, 0, 65536)));
    CHECK(!m.match(third, picture(33, at_step(6), 0, 65536)));
    const PictureValues stopped = picture(33, at_step(2.1f), 0, 65536);
    CHECK(m.match(third, stopped) && !m.match(stopped, picture(33, at_step(3), 0, 0)));
}

// Many things that look the same move all at once, and are drawn in another order
void test_picture_motion_of_many() {
    using b2::gfx::PictureMotion;
    using b2::gfx::PictureValues;
    constexpr b2::u32 kCamera = 3, kNumber = 2;
    constexpr b2::u32 kThings = 120;
    using Place = std::array<float, 3>;
    // Things 2 * i and 2 * i + 1 were in the same place and have another number, as sparks have. Then they part. One in 10 was not
    // there before and comes far from the others, and one in 20 is not there any more.
    const auto was_there = [](b2::u32 i) { return i % 10 != 3; };
    const auto is_there = [](b2::u32 i) { return i % 20 != 6; };
    const auto place = [&](b2::u32 i, float s) {
        const float x = (was_there(i) ? 0.0f : 60.0f) + 3.0f * static_cast<float>(i / 2 % 12), z = 3.0f * static_cast<float>(i / 24), way = i % 2 == 0 ? 0.3f : -0.3f;
        return Place{x + way * s, 1 + 0.01f * static_cast<float>(i) * s, z + way * s};
    };
    for (const bool list : {false, true}) {
        const b2::u32 bank = list ? 5 : 6;
        const auto picture = [&](float s, b2::u32 step, b2::u64 base) {
            PictureValues p;
            PictureValues::Bound bound;
            PictureValues::Reads vertex{}, fragment{};
            vertex[kCamera].fill(0xF);
            vertex[bank].fill(list ? ~0ull : 7);
            fragment[kNumber].fill(1);
            const auto camera = placed(30 + s, 1 + 0.1f * s, 2, 3);
            bound.bank[0][kCamera] = p.add_values(base, reinterpret_cast<const b2::u8*>(camera.data()), 64, false);
            for (b2::u32 n = 0; n < kThings; ++n) {
                const b2::u32 i = n * step % kThings;
                if (!(s == 0 ? was_there(i) : is_there(i))) continue;
                const Place at = place(i, s);
                const auto matrix = placed(static_cast<float>(i / 2) * 7.0f + s, at[0], at[1], at[2]);
                std::array<float, 64> values{};
                std::copy_n(matrix.begin(), 12, values.begin());
                values[60] = s;  // Nothing reads the last ones
                bound.bank[0][bank] = p.add_values(base + 8192 + i * 1024, reinterpret_cast<const b2::u8*>(values.data()), sizeof(values), false);
                const std::array<float, 4> number = {static_cast<float>(i % 2) * 4 + 1, 0.5f, 0.5f, 1};
                bound.bank[1][kNumber] = p.add_values(base + 4096 + i % 2 * 256, reinterpret_cast<const b2::u8*>(number.data()), sizeof(number), false);
                p.add_draw(1, 1, false, bound, vertex, fragment);
            }
            return p;
        };
        const auto comes_from_its_own = [&](const PictureMotion& m) {
            std::vector<b2::u8> all(m.bytes());
            m.write(0, all.data());
            b2::u32 found = 0;
            for (const auto& block : m.blocks()) {
                if (block.place < 8192) continue;
                const b2::u32 i = static_cast<b2::u32>((block.place - 8192) / 1024);
                std::array<float, 12> v{};
                std::memcpy(v.data(), all.data() + block.offset, sizeof(v));
                const Place before = place(i, 0);
                CHECK(was_there(i) && std::abs(v[3] - before[0]) + std::abs(v[7] - before[1]) + std::abs(v[11] - before[2]) < 1e-3f);
                ++found;
            }
            b2::u32 all_there = 0;
            for (b2::u32 i = 0; i < kThings; ++i) all_there += was_there(i) && is_there(i);
            CHECK(found == all_there);
        };
        PictureMotion m;
        CHECK(m.match(picture(0, 1, 0), picture(1, 1, 0)));
        comes_from_its_own(m);
        CHECK(m.match(picture(0, 1, 0), picture(1, 49, 0)));
        comes_from_its_own(m);
    }
}

void test_picture_motion_of_lists() {
    using b2::gfx::PictureMotion;
    using b2::gfx::PictureValues;
    constexpr b2::u32 kCamera = 3, kBones = 5, kFlat = 7;
    using Values = std::vector<float>;
    const auto picture = [](b2::u32 bank, const std::vector<Values>& things, b2::u64 base) {
        PictureValues p;
        PictureValues::Bound bound;
        PictureValues::Reads vertex{};
        vertex[kCamera].fill(0xF);
        vertex[bank].fill(bank == kBones ? ~0ull : 0xF);
        const auto camera = placed(30, 1, 2, 3);
        bound.bank[0][kCamera] = p.add_values(base, reinterpret_cast<const b2::u8*>(camera.data()), 64, false);
        for (const Values& v : things) {
            base += 4096;
            bound.bank[0][bank] = p.add_values(base, reinterpret_cast<const b2::u8*>(v.data()), static_cast<b2::u32>(v.size() * 4), false);
            p.add_draw(7, bank, bank == kFlat, bound, vertex, {});
        }
        return p;
    };
    const auto halfway = [](const PictureMotion& m) {
        std::vector<b2::u8> all(m.bytes());
        m.write(0.5f, all.data());
        Values values(all.size() / 4);
        std::memcpy(values.data(), all.data(), all.size());
        return values;
    };

    // Five bones in a place for 32 rows, the second of them stretched, and after them what was there from something else
    const auto bones = [](float x, float rest) {
        Values v(32 * 4, rest);
        for (b2::u32 i = 0; i < 5; ++i) {
            auto m = placed(static_cast<float>(i) * 40.0f, x + static_cast<float>(i), 1, 2);
            if (i == 1) m = {1, 0.9f, 0.9f, x + 1, 0.9f, 1, 0.9f, 1, 0.9f, 0.9f, 1, 2};
            std::copy_n(m.begin(), 12, v.begin() + i * 12);
        }
        return v;
    };
    PictureMotion m;
    CHECK(m.match(picture(kBones, {bones(0, 3)}, 0), picture(kBones, {bones(0.5f, 4)}, 65536)));
    const Values between = halfway(m);
    CHECK(between.size() == 32 * 4);
    for (b2::u32 i = 0; i < 5 && between.size() == 32 * 4; ++i) CHECK(std::abs(between[i * 12 + 3] - (0.25f + static_cast<float>(i))) < 1e-4f);
    CHECK(between.size() == 32 * 4 && between.back() == 4);

    // Two boats of one bone each, in places for 16 rows where the rest is what was there from other things
    const auto boat = [&](float x, float rest) {
        Values v(16 * 4, rest);
        const auto matrix = placed(0, x, 0, 0);
        std::copy_n(matrix.begin(), 12, v.begin());
        return v;
    };
    CHECK(m.match(picture(kBones, {boat(0, 1), boat(5, 2)}, 0), picture(kBones, {boat(0.2f, 2), boat(5.2f, 1)}, 65536)));
    if (const Values v = halfway(m); v.size() == 2 * 16 * 4) {
        CHECK(std::abs(v[3] - 0.1f) < 1e-4f && std::abs(v[16 * 4 + 3] - 5.1f) < 1e-4f);
    } else {
        CHECK(false);
    }

    // It goes far in each step, or it is put elsewhere at once
    const auto goes = [&](float first, float second, float third) {
        const auto a = picture(kBones, {bones(first, 3)}, 0), b = picture(kBones, {bones(second, 3)}, 65536), c = picture(kBones, {bones(third, 3)}, 0);
        m.match(a, b);
        return m.match(b, c);
    };
    CHECK(goes(0, 3, 6) && goes(0, 3, 5) && goes(0, 0, 0.3f));
    CHECK(!goes(0, 0, 3) && !goes(0, 0.1f, -3));

    // One bone each, going faster, and what was there is a matrix that the place of the other had in the step before
    const auto with_rest = [](float x, float rest) {
        Values v(16 * 4, 0.5f);
        for (const auto& [row, at] : {std::pair(0, x), std::pair(7, rest)}) {
            const auto matrix = placed(0, at, -300, 0);
            std::copy_n(matrix.begin(), 12, v.begin() + row * 4);
        }
        return v;
    };
    const auto slow = picture(kBones, {with_rest(0.1f, 1), with_rest(5.1f, 2)}, 65536);
    CHECK(m.match(picture(kBones, {with_rest(0, 1), with_rest(5, 2)}, 0), slow) && m.match(slow, picture(kBones, {with_rest(0.4f, 2), with_rest(5.4f, 1)}, 0)));
    if (const Values v = halfway(m); v.size() == 2 * 16 * 4) {
        CHECK(std::abs(v[3] - 0.25f) < 1e-4f && std::abs(v[16 * 4 + 3] - 5.25f) < 1e-4f);
    } else {
        CHECK(false);
    }

    // Clouds over a map: one starts again on the other side, without passing by the places between, and goes on from there
    const std::array<PictureValues, 4> sky{picture(kBones, {with_rest(1, 3), with_rest(0.2f, 3)}, 0), picture(kBones, {with_rest(1.01f, 3), with_rest(0.21f, 3)}, 65536),
                                           picture(kBones, {with_rest(0, 3), with_rest(0.22f, 3)}, 0), picture(kBones, {with_rest(0.01f, 3), with_rest(0.23f, 3)}, 65536)};
    for (b2::u32 i = 1; i < sky.size(); ++i) {
        CHECK(m.match(sky[i - 1], sky[i]));
        const Values v = halfway(m);
        const std::size_t clouds = i == 2 ? 1 : 2;
        CHECK(v.size() == clouds * 16 * 4);
        if (v.size() != clouds * 16 * 4) continue;
        CHECK(clouds == 1 || std::abs(v[3] - (i == 1 ? 1.005f : 0.005f)) < 1e-4f);
        CHECK(std::abs(v[(clouds - 1) * 16 * 4 + 3] - (0.195f + 0.01f * static_cast<float>(i))) < 1e-4f);
    }

    // Between two rectangles that move appears another, which was nowhere before
    const auto flat = [](float x, float y) { return Values{1, 0, 0, x, 0, 1, 0, y, 0, 0, 1, 10, 0, 0, 1, 10}; };
    CHECK(m.match(picture(kFlat, {flat(-5, 0), flat(5, 0)}, 0), picture(kFlat, {flat(0, 1), flat(-4.5f, 0), flat(4.5f, 0)}, 65536)));
    CHECK(m.blocks().size() == 2 && m.blocks()[0].place == 65536 + 2 * 4096 && m.blocks()[1].place == 65536 + 3 * 4096);
    CHECK(!m.match(picture(kFlat, {flat(-5, 0)}, 0), picture(kFlat, {flat(5, 0)}, 65536)));

    // One that is drawn twice in the same place
    CHECK(m.match(picture(kFlat, {flat(1, 0), flat(1, 0)}, 0), picture(kFlat, {flat(1.2f, 0), flat(1.2f, 0)}, 65536)) && m.blocks().size() == 2);
}

void test_place_in_window() {
    using b2::gfx::halvings;
    using b2::gfx::place_in_window;
    const auto is = [](VkRect2D r, int x, int y, unsigned w, unsigned h) { return r.offset.x == x && r.offset.y == y && r.extent.width == w && r.extent.height == h; };
    CHECK(is(place_in_window({1280, 720}, {1920, 1080}), 0, 0, 1920, 1080));
    CHECK(is(place_in_window({1280, 720}, {1920, 1200}), 0, 60, 1920, 1080));
    CHECK(is(place_in_window({1280, 720}, {3440, 1440}), 440, 0, 2560, 1440));
    CHECK(is(place_in_window({3840, 2160}, {1, 1}), 0, 0, 1, 1));
    CHECK(halvings({1280, 720}, {1920, 1080}) == 0 && halvings({3840, 2160}, {1920, 1080}) == 0);
    CHECK(halvings({7680, 4320}, {1920, 1080}) == 1 && halvings({7680, 4320}, {1280, 720}) == 2);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc >= 3 && std::strcmp(argv[1], "--validate-shaders") == 0) {
        run_shader_dir_validation(argv[2], argc >= 4 ? argv[3] : nullptr);
    } else {
        test_tegra_swizzle_roundtrip();
        test_astc_decoder();
        test_texture_convert();
        test_gpu_caps();
        test_picture_scale();
        test_picture_motion();
        test_picture_motion_of_light();
        test_picture_motion_of_lists();
        test_picture_motion_in_flight();
        test_picture_motion_of_many();
        test_place_in_window();
        test_sync_wait_delivers_counters();
        test_vk_headless_context();
    }
    if (g_fails == 0) {
        std::printf("[b2_gfx_tests] ALL PASSED!\n");
        return 0;
    }
    std::fprintf(stderr, "[b2_gfx_tests] %d FAILURES!\n", g_fails);
    return 1;
}
