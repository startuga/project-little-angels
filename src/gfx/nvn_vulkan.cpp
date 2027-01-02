#include "gfx/nvn_vulkan.hpp"

#include "gfx/ambient_occlusion.hpp"
#include "gfx/gpu_caps.hpp"
#include "gfx/image_memory.hpp"
#include "gfx/button_pictures.hpp"
#include "gfx/larger_pictures.hpp"
#include "gfx/maxwell_shader.hpp"
#include "gfx/menu_output.hpp"
#include "gfx/nvn_types.hpp"
#include "gfx/picture_presenter.hpp"
#include "gfx/scene_upscaler.hpp"
#include "gfx/picture_scale.hpp"
#include "gfx/shader_parts.hpp"
#include "gfx/tegra_swizzle.hpp"
#include "gfx/texture_convert.hpp"
#include "gfx/texture_decoder.hpp"
#include "gfx/vk_context.hpp"
#include "gfx/window_output.hpp"
#include "menu/game_menu.hpp"
#include "platform/host_audio.hpp"
#include "platform/host_input.hpp"
#include "platform/upscaler_files.hpp"
#include "runtime/cheats.hpp"
#include "runtime/game_clock.hpp"
#include "runtime/game_options.hpp"
#include "runtime/memory.hpp"

#include <SDL3/SDL_timer.h>

#include <algorithm>
#include <array>
#include <bit>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <thread>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#ifdef B2_RECORD_PROFILE
extern "C" int __llvm_profile_write_file();  // The compiler adds it
#endif

namespace b2::gfx {

namespace {

using namespace b2::rt;

// =============================================================================
// Minimal Zero-Dependency PNG Writer (Valid Uncompressed Zlib-Stored 24/32-bit PNG)
// =============================================================================

u32 crc32_compute(const u8* data, std::size_t len) {
    static u32 table[256];
    static bool init = false;
    if (!init) {
        for (u32 i = 0; i < 256; ++i) {
            u32 c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            table[i] = c;
        }
        init = true;
    }
    u32 c = 0xFFFFFFFFu;
    for (std::size_t i = 0; i < len; ++i) c = table[(c ^ data[i]) & 0xFFu] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

u32 adler32_compute(const u8* data, std::size_t len) {
    u32 a = 1, b = 0;
    for (std::size_t i = 0; i < len; ++i) {
        a = (a + data[i]) % 65521u;
        b = (b + a) % 65521u;
    }
    return (b << 16) | a;
}

void png_push_be32(std::vector<u8>& out, u32 v) {
    out.push_back(static_cast<u8>((v >> 24) & 0xFFu));
    out.push_back(static_cast<u8>((v >> 16) & 0xFFu));
    out.push_back(static_cast<u8>((v >> 8) & 0xFFu));
    out.push_back(static_cast<u8>(v & 0xFFu));
}

void png_push_chunk(std::vector<u8>& out, const char tag[4], const u8* data, std::size_t len) {
    png_push_be32(out, static_cast<u32>(len));
    const std::size_t tag_pos = out.size();
    out.insert(out.end(), tag, tag + 4);
    if (len > 0) out.insert(out.end(), data, data + len);
    const u32 crc = crc32_compute(out.data() + tag_pos, len + 4);
    png_push_be32(out, crc);
}

// What a picture of 16-bit floating point numbers is on a screen that cannot show more light than white
std::vector<u8> cut_to_8_bits(const std::vector<u8>& pixels) {
    std::vector<u8> out(pixels.size() / 2);
    for (std::size_t i = 0; i < out.size(); ++i) {
        const u32 half = static_cast<u32>(pixels[2 * i] | pixels[2 * i + 1] << 8), exponent = half >> 10 & 31;
        const float value = std::ldexp(static_cast<float>((half & 1023) + (exponent ? 1024 : 0)), static_cast<int>(std::max(exponent, 1u)) - 25);
        out[i] = half >> 15 ? 0 : static_cast<u8>(std::min(value, 1.0f) * 255.0f + 0.5f);
    }
    return out;
}

bool write_rgba8_png(const std::filesystem::path& path, u32 w, u32 h, const u8* rgba, bool swap_rb) {
    if (w == 0 || h == 0 || !rgba) return false;
    const std::size_t stride = static_cast<std::size_t>(w) * 4u + 1u;
    std::vector<u8> raw(stride * h);
    for (u32 y = 0; y < h; ++y) {
        u8* dst = raw.data() + static_cast<std::size_t>(y) * stride;
        dst[0] = 0;  // filter None
        const u8* src = rgba + static_cast<std::size_t>(y) * w * 4u;
        if (!swap_rb) {
            std::memcpy(dst + 1, src, static_cast<std::size_t>(w) * 4u);
        } else {
            for (u32 x = 0; x < w; ++x) {
                dst[1 + x * 4 + 0] = src[x * 4 + 2];
                dst[1 + x * 4 + 1] = src[x * 4 + 1];
                dst[1 + x * 4 + 2] = src[x * 4 + 0];
                dst[1 + x * 4 + 3] = 255;
            }
        }
        // Force opaque alpha for clean screenshot viewing
        if (!swap_rb) {
            for (u32 x = 0; x < w; ++x) dst[1 + x * 4 + 3] = 255;
        }
    }

    // Wrap raw scanlines in valid uncompressed zlib stored blocks (max 65535 bytes/block)
    std::vector<u8> zbuf;
    zbuf.reserve(raw.size() + 64);
    zbuf.push_back(0x78);  // CMF
    zbuf.push_back(0x01);  // FLG (no dict, FCHECK valid: 0x7801 % 31 == 0)
    std::size_t pos = 0;
    while (pos < raw.size()) {
        const std::size_t chunk = std::min<std::size_t>(65535u, raw.size() - pos);
        const bool last = (pos + chunk == raw.size());
        zbuf.push_back(last ? 0x01 : 0x00);
        const u16 len16 = static_cast<u16>(chunk);
        const u16 nlen16 = static_cast<u16>(~len16);
        zbuf.push_back(static_cast<u8>(len16 & 0xFFu));
        zbuf.push_back(static_cast<u8>(len16 >> 8));
        zbuf.push_back(static_cast<u8>(nlen16 & 0xFFu));
        zbuf.push_back(static_cast<u8>(nlen16 >> 8));
        zbuf.insert(zbuf.end(), raw.begin() + static_cast<std::ptrdiff_t>(pos),
                    raw.begin() + static_cast<std::ptrdiff_t>(pos + chunk));
        pos += chunk;
    }
    png_push_be32(zbuf, adler32_compute(raw.data(), raw.size()));

    std::vector<u8> png;
    static constexpr u8 kSig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    png.insert(png.end(), kSig, kSig + 8);
    u8 ihdr[13]{};
    ihdr[0] = static_cast<u8>((w >> 24) & 0xFFu);
    ihdr[1] = static_cast<u8>((w >> 16) & 0xFFu);
    ihdr[2] = static_cast<u8>((w >> 8) & 0xFFu);
    ihdr[3] = static_cast<u8>(w & 0xFFu);
    ihdr[4] = static_cast<u8>((h >> 24) & 0xFFu);
    ihdr[5] = static_cast<u8>((h >> 16) & 0xFFu);
    ihdr[6] = static_cast<u8>((h >> 8) & 0xFFu);
    ihdr[7] = static_cast<u8>(h & 0xFFu);
    ihdr[8] = 8;  // bit depth
    ihdr[9] = 6;  // RGBA
    png_push_chunk(png, "IHDR", ihdr, 13);
    png_push_chunk(png, "IDAT", zbuf.data(), zbuf.size());
    png_push_chunk(png, "IEND", nullptr, 0);

    std::ofstream f(path, std::ios::binary);
    if (!f) return false;
    f.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
    return f.good();
}

// =============================================================================
// Packed Guest-Memory POD State Structs (Strict Official NVN Struct Byte Limits)
// =============================================================================

struct PackedVertexAttrib {  // 4 bytes (NVNvertexAttribState == 4 bytes)
    u32 raw = 0;
    void set_defaults() { raw = 0; }
    void set_format(u32 fmt, u32 rel_off) {
        raw = (raw & 0x0000001Fu) | ((fmt & 0xFFu) << 8) | ((rel_off & 0x3FFFu) << 16) | 0x80000000u;
    }
    void set_stream(u32 stream) { raw = (raw & ~0x1Fu) | (stream & 0x1Fu); }
    u32 stream() const { return raw & 0x1Fu; }
    u32 format() const { return (raw >> 8) & 0xFFu; }
    u32 rel_offset() const { return (raw >> 16) & 0x3FFFu; }
    bool valid() const { return (raw & 0x80000000u) != 0 && format() != 0; }
};
static_assert(sizeof(PackedVertexAttrib) == 4);

struct PackedVertexStream {  // 8 bytes (NVNvertexStreamState == 8 bytes)
    u32 stride = 0;
    u32 divisor = 0;
};
static_assert(sizeof(PackedVertexStream) == 8);

struct PackedBlendState {  // 8 bytes (NVNblendState == 8 bytes)
    u8 target = 0;
    u8 src_c = 2;   // ONE
    u8 dst_c = 1;   // ZERO
    u8 src_a = 2;   // ONE
    u8 dst_a = 1;   // ZERO
    u8 eq_c = 1;    // ADD
    u8 eq_a = 1;    // ADD
    u8 flags = 0;
    void set_defaults() {
        target = 0; src_c = 2; dst_c = 1; src_a = 2; dst_a = 1; eq_c = 1; eq_a = 1; flags = 0;
    }
};
static_assert(sizeof(PackedBlendState) == 8);

struct PackedColorState {  // 4 bytes (NVNcolorState == 4 bytes)
    u8 blend_enables = 0;
    u8 alpha_func = 8;  // ALWAYS
    u8 logic_op = 0;
    u8 pad = 0;
    void set_defaults() { blend_enables = 0; alpha_func = 8; logic_op = 0; pad = 0; }
};
static_assert(sizeof(PackedColorState) == 4);

struct PackedChannelMask {  // 4 bytes (NVNchannelMaskState == 4 bytes)
    u32 masks = 0xFFFFFFFFu;  // 4 bits per RT 0..7
    void set_defaults() { masks = 0xFFFFFFFFu; }
    void set(u32 idx, bool r, bool g, bool b, bool a) {
        if (idx >= 8) return;
        const u32 m = (r ? 1u : 0u) | (g ? 2u : 0u) | (b ? 4u : 0u) | (a ? 8u : 0u);
        masks = (masks & ~(0xFu << (idx * 4))) | (m << (idx * 4));
    }
    VkColorComponentFlags vk_mask(u32 idx) const {
        const u32 m = (masks >> (idx * 4)) & 0xFu;
        return static_cast<VkColorComponentFlags>(m);
    }
};
static_assert(sizeof(PackedChannelMask) == 4);

struct PackedDepthStencil {  // 8 bytes (NVNdepthStencilState == 8 bytes)
    u64 raw = 0;
    void set_defaults() {
        raw = 0;
        set_depth_test(false);
        set_depth_write(true);
        set_depth_func(2);  // LESS
        set_stencil_test(false);
        set_stencil_func(3, 8);        // ALWAYS
        set_stencil_op(3, 1, 1, 1);    // KEEP
    }
    void set_depth_test(bool en)  { raw = (raw & ~1ULL) | (en ? 1ULL : 0ULL); }
    void set_depth_write(bool en) { raw = (raw & ~2ULL) | (en ? 2ULL : 0ULL); }
    void set_depth_func(u32 f)    { raw = (raw & ~(0xFULL << 2)) | ((u64(f) & 0xFULL) << 2); }
    void set_stencil_test(bool e) { raw = (raw & ~(1ULL << 6)) | (e ? (1ULL << 6) : 0ULL); }
    void set_stencil_func(u32 faces, u32 f) {
        if (faces & 1u) raw = (raw & ~(0xFULL << 7)) | ((u64(f) & 0xFULL) << 7);
        if (faces & 2u) raw = (raw & ~(0xFULL << 11)) | ((u64(f) & 0xFULL) << 11);
    }
    void set_stencil_op(u32 faces, u32 fail, u32 zfail, u32 zpass) {
        if (faces & 1u) {
            raw = (raw & ~(0xFFFULL << 15)) |
                  ((u64(fail) & 0xFULL) << 15) | ((u64(zfail) & 0xFULL) << 19) | ((u64(zpass) & 0xFULL) << 23);
        }
        if (faces & 2u) {
            raw = (raw & ~(0xFFFULL << 27)) |
                  ((u64(fail) & 0xFULL) << 27) | ((u64(zfail) & 0xFULL) << 31) | ((u64(zpass) & 0xFULL) << 35);
        }
    }
    bool depth_test() const  { return (raw & 1ULL) != 0; }
    bool depth_write() const { return (raw & 2ULL) != 0; }
    u32 depth_func() const   { return static_cast<u32>((raw >> 2) & 0xFULL); }
    bool stencil_test() const { return ((raw >> 6) & 1ULL) != 0; }
    u32 front_func() const   { return static_cast<u32>((raw >> 7) & 0xFULL); }
    u32 back_func() const    { return static_cast<u32>((raw >> 11) & 0xFULL); }
    u32 front_fail() const   { return static_cast<u32>((raw >> 15) & 0xFULL); }
    u32 front_zfail() const  { return static_cast<u32>((raw >> 19) & 0xFULL); }
    u32 front_zpass() const  { return static_cast<u32>((raw >> 23) & 0xFULL); }
    u32 back_fail() const    { return static_cast<u32>((raw >> 27) & 0xFULL); }
    u32 back_zfail() const   { return static_cast<u32>((raw >> 31) & 0xFULL); }
    u32 back_zpass() const   { return static_cast<u32>((raw >> 35) & 0xFULL); }
};
static_assert(sizeof(PackedDepthStencil) == 8);

struct PackedPolygonState {  // 4 bytes (NVNpolygonState == 4 bytes)
    u8 cull_face = 0;    // 0=NONE, 1=FRONT, 2=BACK, 3=FRONT_AND_BACK
    u8 front_face = 1;   // 0=CW, 1=CCW
    u8 polygon_mode = 2; // 0=POINT, 1=LINE, 2=FILL
    u8 offset_enables = 0;
    void set_defaults() { cull_face = 0; front_face = 1; polygon_mode = 2; offset_enables = 0; }
};
static_assert(sizeof(PackedPolygonState) == 4);

struct PackedMultisample {  // 12 bytes (NVNmultisampleState == 24 bytes)
    u32 samples = 1;
    u32 ms_enable = 0;
    u32 a2c_enable = 0;
    void set_defaults() { samples = 1; ms_enable = 0; a2c_enable = 0; }
};

struct PackedTextureView {  // 36 bytes (NVNtextureView == 40 bytes)
    u32 flags = 0;  // bit0=levels, 1=layers, 2=format, 3=target, 4=swizzle, 5=ds_mode
    u32 min_level = 0;
    u32 num_levels = 0;
    u32 min_layer = 0;
    u32 num_layers = 0;
    u32 format = 0;
    u32 target = 1;
    u8 swz[4] = {2, 3, 4, 5};  // R, G, B, A
    u32 ds_mode = 0;           // 0=DEPTH, 1=STENCIL
    void set_defaults() {
        flags = 0; min_level = 0; num_levels = 0; min_layer = 0; num_layers = 0;
        format = 0; target = 1; swz[0] = 2; swz[1] = 3; swz[2] = 4; swz[3] = 5; ds_mode = 0;
    }
};
static_assert(sizeof(PackedTextureView) <= 40);

// =============================================================================
// Host NVN Resource Objects & Command Stream Representation
// =============================================================================

struct NvnMemPoolBuilder {
    u64 cpu_va = 0;
    u64 size = 0;
    u32 flags = 0;
};

struct NvnMemPool {
    u64 pool_va = 0;
    u64 cpu_va = 0;
    u64 gpu_va = 0;
    u64 size = 0;
    u32 flags = 0;
    // The pool's own guest memory imported as a VkBuffer, created on the first large VB/IB bind
    VkBuffer vk_buf = VK_NULL_HANDLE;
    VkDeviceMemory vk_mem = VK_NULL_HANDLE;
    bool import_tried = false;
};

struct NvnBufBuilder {
    u64 pool_va = 0;
    u64 offset = 0;
    u64 size = 0;
};

struct NvnTexBuilder {
    u32 flags = 0;
    u32 target = 1;  // 2D
    u32 width = 1;
    u32 height = 1;
    u32 depth = 1;
    u32 levels = 1;
    u32 format = 37; // RGBA8
    u32 samples = 0;
    u32 stride = 0;
    bool has_packaged = false;
    u8 packaged_layout[8]{};
    u64 pool_va = 0;
    u64 pool_offset = 0;
};

struct NvnTexture;

// Shared Vulkan VkImage backing for NVN memory-pool texture aliasing!
struct VkImageBacking {
    VkDevice dev = VK_NULL_HANDLE;
    VkImage image = VK_NULL_HANDLE;
    ImageMemory* pool = nullptr;
    ImageMemory::Allocation memory;
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    PictureScale scale;  // Every size elsewhere is the one of the game
    bool is_gpu_written = false;
    bool cut_is_current = false;  // Its copy has what it has now, see NvnVulkanEngine::CutPicture
    bool is_finished = false;  // It has a copy of the finished picture now, and not of the 3D scene
    u64 changes = 0;           // Goes up when something is written to it
    // Another image with the same picture before it was cut at white, as long as none of the two changes. See light_picture.
    struct {
        std::weak_ptr<VkImageBacking> in;
        u64 its_changes = 0, changes = 0;
    } light;
    u64 copied_in = 0;  // The last picture with a copy of the finished one to this, and how many there were without a pause
    u32 copies = 0;
    u64 used_in = 0;  // The last picture with this image in `layouts_before`
    struct Use {
        u64 submission = 0;
        bool reads_first = false, writes = false;
    };
    std::array<Use, 2> uses;  // Of the last two submissions with NvnVulkanEngine::notes_uses
    std::shared_ptr<NvnTexture> large;  // See NvnVulkanEngine::current
    bool is_large_now = false;          // What was drawn or copied last is in there
    ~VkImageBacking() {
        if (dev != VK_NULL_HANDLE) {
            if (image != VK_NULL_HANDLE) vkDestroyImage(dev, image, nullptr);
            if (memory.memory != VK_NULL_HANDLE) pool->release(dev, memory);
        }
    }
};

struct BackingKey {
    u64 pool_va = 0;
    u64 pool_offset = 0;
    u32 width = 0, height = 0, depth = 0, levels = 0, array_layers = 0, target = 0;
    VkFormat vk_format = VK_FORMAT_UNDEFINED;
    u32 astc = 0;  // 1 if the CPU decodes it, 2 if the graphics card does. The images for those are made in another way.
    bool operator==(const BackingKey& o) const {
        return pool_va == o.pool_va && pool_offset == o.pool_offset &&
               width == o.width && height == o.height && depth == o.depth &&
               levels == o.levels && array_layers == o.array_layers &&
               target == o.target && vk_format == o.vk_format && astc == o.astc;
    }
};

struct BackingKeyHash {
    std::size_t operator()(const BackingKey& k) const {
        u64 h = 14695981039346656037ULL;
        const auto mix = [&](u64 v) { h ^= v; h *= 1099511628211ULL; };
        mix(k.pool_va);
        mix(k.pool_offset);
        mix((static_cast<u64>(k.width) << 32) | k.height);
        mix((static_cast<u64>(k.depth) << 32) | (static_cast<u64>(k.levels) << 16) | k.array_layers);
        mix((static_cast<u64>(k.target) << 32) | static_cast<u32>(k.vk_format));
        return static_cast<std::size_t>(h);
    }
};

static inline bool is_linear_tex(u32 flags, u32 stride, bool has_packaged) {
    // Official NVNtextureFlags: 0x01=DISPLAY, 0x04=VIEW_COMPATIBLE, 0x08=COMPRESSIBLE, 0x10=LINEAR, 0x20=SPARSE
    return ((flags & 0x10u) != 0) || (stride > 0 && !has_packaged);
}

struct NvnTexture {
    u64 tex_va = 0;
    u32 flags = 0;
    u32 target = 1;
    u32 width = 1;
    u32 height = 1;
    u32 depth = 1;
    u32 levels = 1;
    u32 samples = 1;
    u32 nvn_format = 37;
    u32 stride = 0;
    bool has_packaged = false;
    u8 packaged_layout[8]{};
    u64 pool_va = 0;
    u64 pool_offset = 0;
    u64 cpu_va = 0;
    u64 storage_size = 0;

    VkFormat vk_format = VK_FORMAT_R8G8B8A8_UNORM;
    VkFormat plain_format = VK_FORMAT_R8G8B8A8_UNORM;  // The one it has without more light
    bool unpack_rgba4 = false;
    bool decode_astc = false;
    bool decode_on_card = false;  // By `texture_decoder`, which then writes to the image
    bool is_depth = false;
    bool is_stencil = false;
    bool cube_compatible = false;
    bool mutable_format = false;
    bool more_light = false;  // The game makes it in 8 bits, but here it can have more light than white
    bool is_scene = false;    // It has it, and is the 3D scene or a copy of it, not a finished picture
    u32 array_layers = 1;

    std::shared_ptr<VkImageBacking> backing;
    VkImage image = VK_NULL_HANDLE;  // non-owning cache of backing->image
    VkImageView attach_view = VK_NULL_HANDLE;
    VkImageView sample_view = VK_NULL_HANDLE;
    VkImageViewType sample_view_type = VK_IMAGE_VIEW_TYPE_2D;
    bool dirty_cpu_upload = false;
    u32 flush_count = 0;
    std::unordered_map<u64, std::pair<VkImageView, VkImageViewType>> extra_views;
};

struct NvnSamplerBuilder {
    u32 min_filter = 1;  // LINEAR
    u32 mag_filter = 1;  // LINEAR
    u32 wrap_s = 0;      // CLAMP_TO_EDGE
    u32 wrap_t = 0;
    u32 wrap_r = 0;
    float min_lod = 0.0f;
    float max_lod = 1000.0f;
    float lod_bias = 0.0f;
    float max_aniso = 1.0f;
    u32 cmp_mode = 0;
    u32 cmp_func = 2;
    float border[4]{0, 0, 0, 0};
};

struct NvnSampler {
    VkSampler sampler = VK_NULL_HANDLE;
    VkSampler sharp = VK_NULL_HANDLE;  // See NvnVulkanEngine::sharp_handle
    u32 sharp_slot = 0;                // Its place, which stays when there is no `sharp` any more
    u32 smooth_slot = 0;  // See NvnVulkanEngine::interface_handle
    VkSamplerCreateInfo original{};  // What the game asked for
    bool between_levels = false;     // It is smooth, and uses the smaller versions of a texture
    u32 slot_of_sharp() const { return sharp != VK_NULL_HANDLE ? sharp_slot : 0; }
};

// The first of the IDs that the game leaves free: its pool of samplers ends here, and the one of textures at 10496
constexpr u32 kFirstSharpSampler = 3328;
constexpr u32 kFirstLargerPicture = 12288;
constexpr u32 kCutPictures = 4, kLightPlaces = 5, kFirstCutPicture = kFirstLargerPicture - kLightPlaces;
constexpr u32 kShadePlace = kFirstCutPicture - 1;  // Of the picture of AmbientOcclusion
constexpr u32 kLargePlaces = 16, kFirstLargePlace = kShadePlace - kLargePlaces;  // See NvnVulkanEngine::large_version
constexpr u32 kUpscaledPlace = kFirstLargePlace - 1;  // Of the picture of SceneUpscaler
// Only what the game draws flat over the picture has vertices of this size, in bytes
constexpr u32 kInterfaceVertex = 48;
constexpr u32 kPlainVertex = 12;  // Of the effects over the whole picture and of the recorded movies
constexpr u32 kEffectVertex = 32;  // Of flat pictures that are not of the interface, like the moon at the start of the story

struct NvnProgramStage {
    MaxwellStage stage = MaxwellStage::Unknown;
    CompiledShader compiled;
    VkShaderModule module = VK_NULL_HANDLE;
    u64 shader_hash = 0;
    std::unordered_map<u64, VkShaderModule> variants;  // See compile_and_cache_shader
    std::unordered_map<u64, VkShaderModule> motion_variants;  // The same ones, that also write what SceneUpscaler needs
    u64 gpu_data = 0;
    u64 ctrl_va = 0;
};

struct NvnProgram {
    u64 prog_va = 0;
    std::vector<NvnProgramStage> stages;
};

struct NvnWindow {
    u64 win_va = 0;
    u32 present_interval = 1;
    std::vector<u64> textures;
    u32 next_acquire_idx = 0;
};

// Typed recorded command buffer commands
enum class CmdKind : u8 {
    SetRenderTargets,
    BindProgram,
    BindUniformBuffer,
    BindTexture,
    BindVertexBuffer,
    BindVertexAttribState,
    BindVertexStreamState,
    BindBlendState,
    BindColorState,
    BindChannelMaskState,
    BindDepthStencilState,
    BindPolygonState,
    BindMultisampleState,
    SetViewport,
    SetScissor,
    SetDepthRange,
    SetDepthBounds,
    SetBlendColor,
    SetAlphaRef,
    SetStencilRef,
    SetStencilMask,
    SetStencilValueMask,
    SetPolygonOffsetClamp,
    SetRasterizerDiscard,
    SetDepthClamp,
    ResetCounter,
    ReportCounter,
    ClearTexture,
    ClearColor,
    ClearDepthStencil,
    CopyTextureToTexture,
    Downsample,
    Barrier,
    DrawArrays,
    DrawElementsBaseVertex,
};

struct RtPayload {
    std::array<u64, 8> rt_tex{};
    std::array<PackedTextureView, 8> rt_views{};
    std::array<bool, 8> rt_has_view{};
    u64 ds_tex = 0;
    PackedTextureView ds_view{};
    bool ds_has_view = false;
};

struct CopyPayload {
    PackedTextureView v0{};
    PackedTextureView v1{};
    bool has_v0 = false;
    bool has_v1 = false;
    struct Region { i32 x = 0, y = 0, z = 0, w = 0, h = 0, d = 0; bool valid = false; } r0{}, r1{};
};

// Compact 56-byte trivially-copyable POD command (fits inside 1 CPU cache line; zero heap allocs!)
struct RecordedCmd {
    CmdKind kind = CmdKind::Barrier;
    u32 u0 = 0, u1 = 0, u2 = 0;
    u64 a0 = 0, a1 = 0;
    union {
        float f[4];
        i32 i[4];
    };
    u32 extra = 0;
    u32 pad = 0;
};
static_assert(sizeof(RecordedCmd) == 56);
static_assert(std::is_trivially_copyable_v<RecordedCmd>);

struct NvnCommandList {
    std::vector<RecordedCmd> cmds;
    std::vector<RtPayload> rt_payloads;
    std::vector<CopyPayload> copy_payloads;
    std::vector<PackedVertexAttrib> vas_pool;
    std::vector<PackedVertexStream> vss_pool;

    void clear() {
        cmds.clear();
        rt_payloads.clear();
        copy_payloads.clear();
        vas_pool.clear();
        vss_pool.clear();
    }
};

struct NvnCommandBuffer {
    NvnCommandList list;
    bool recording = false;
};

// Graphics pipeline cache key (pure Vulkan 1.3 core!). Compared and hashed as raw bytes, so it must not have padding.
struct PipelineKey {
    VkShaderModule vs = VK_NULL_HANDLE;
    VkShaderModule fs = VK_NULL_HANDLE;
    u32 num_colors = 0;
    std::array<VkFormat, 8> color_fmts{};
    VkFormat depth_fmt = VK_FORMAT_UNDEFINED;
    VkFormat stencil_fmt = VK_FORMAT_UNDEFINED;
    u32 samples = 1;
    u32 prim_class = 2;  // 0=point, 1=line, 2=triangle
    u32 poly_mode = 2;   // FILL
    u32 blend_enables = 0;
    u32 depth_clamp = 0;
    u32 color_masks = 0xFFFFFFFFu;
    std::array<PackedBlendState, 8> blends{};
    u32 num_attribs = 0;
    u32 vs_input_mask = 0xFFFFFFFFu;
    std::array<u32, 16> attrib_raw{};
    u32 num_streams = 0;
    std::array<u64, 16> stream_raw{};

    bool operator==(const PipelineKey& o) const {
        return std::memcmp(this, &o, sizeof(PipelineKey)) == 0;
    }
};
static_assert(std::has_unique_object_representations_v<PipelineKey>);

struct PipelineKeyHash {
    std::size_t operator()(const PipelineKey& k) const {
        const auto* p = reinterpret_cast<const u8*>(&k);
        u64 h = 14695981039346656037ULL;
        for (std::size_t i = 0; i < sizeof(PipelineKey); ++i) {
            h ^= p[i];
            h *= 1099511628211ULL;
        }
        return static_cast<std::size_t>(h);
    }
};

// =============================================================================
// Global NVN -> Vulkan 1.3 Backend Engine
// =============================================================================

struct NvnVulkanEngine {
    std::mutex mtx;
    VkContext vk;
    ImageMemory image_memory;  // Outlives the textures
    PictureScale screen_scale, shadow_scale;  // Of the finished picture, and of the shadows
    PictureScale scene_scale;  // Of the 3D scene, which is smaller with an upscaler
    PictureShape picture_shape;
    std::vector<std::unique_ptr<VkImageBacking>> half_pictures;  // See shown_picture
    LargerPictures larger_pictures;
    LightOutput light_output;
    bool hdr = false;  // The finished pictures can have more light than white, whether the window shows it or not
    bool scene_light = false;  // And also the 3D scene
    // The 3D scene cut at white in 8 bits, as on the console. All that reads it gets this one, like the glow and the exposure, which
    // would come out stronger. Only what draws it into the scene again and the shader that makes the finished picture get the light.
    struct CutPicture {
        std::weak_ptr<VkImageBacking> of;
        std::unique_ptr<VkImageBacking> backing;
        VkImageView view = VK_NULL_HANDLE;
        u64 last_draw = 0;
        u64 made_in = 0;  // The `picture_serial` of the last cut
        // The scene whose copy from an earlier picture was read in the one of `serial`
        struct {
            std::weak_ptr<VkImageBacking> scene;
            u32 width = 0, height = 0;
            u64 serial = 0;
        } earlier;
    };
    std::array<CutPicture, kCutPictures> cut_pictures;
    u64 cut_draw = 0;
    u32 most_cut_pictures = kCutPictures;  // Less when there is no memory for more
    // Without `scene_light`. In some cutscenes the game copies the finished picture out in 8 bits, prepares it in a second one and
    // brings it back with smoother edges, and all its light would be lost. The picture of the window still has it until then, so
    // what the game does with the copies is done again from there to this one, and it is brought back from this one.
    // `held_picture` has the light of a copy that the game goes on showing after it, see is_held_copy.
    NvnTexture light_picture, held_picture;
    bool no_light_picture = false, no_held_picture = false;  // There is no memory for it
    u64 usual_copy_in = 0;  // The last picture with one of the copies that the game makes in every picture
    u64 usual_copy_before = 0;  // What it was before the last submission
    struct LightPlace {
        std::weak_ptr<VkImageBacking> of;
        VkImageView view = VK_NULL_HANDLE;
    };
    std::array<LightPlace, kLightPlaces> light_places;  // In the places of `cut_pictures`: the three pictures of the window and these two
    std::array<std::weak_ptr<NvnTexture>, kLargePlaces> large_places;
    ButtonPictures button_pictures;
    AmbientOcclusion ambient_occlusion;
    TextureDecoder texture_decoder;  // Only started when the graphics card is chosen for it
    bool initialized = false;
    bool window_origin_upper_left = false;  // NVN default 0 = LOWER_LEFT
    bool depth_zero_to_one = false;         // NVN default 0 = NEAR_MINUS_ONE_TO_ONE
    u32 device_init_tid = 0;

    // Descriptor & pipeline layouts
    std::array<VkDescriptorSetLayout, 2> ubo_set_layouts{};     // bindings 2..16 (15 UBOs), for the VS and the FS
    VkDescriptorSetLayout bindless_set_layout = VK_NULL_HANDLE; // bindings 0/2/3/4: images, binding 1: samplers
    VkPipelineLayout pipeline_layout = VK_NULL_HANDLE;
    VkDescriptorPool bindless_pool = VK_NULL_HANDLE;
    VkDescriptorSet bindless_set = VK_NULL_HANDLE;

    // Fallback 1x1 white images (2D/Cube/2DArray + 3D) & default linear sampler
    VkImage dummy_img = VK_NULL_HANDLE;
    VkDeviceMemory dummy_img_mem = VK_NULL_HANDLE;
    VkImageView dummy_img_view = VK_NULL_HANDLE;
    VkImageView dummy_cube_view = VK_NULL_HANDLE;
    VkImageView dummy_2darr_view = VK_NULL_HANDLE;
    VkImage dummy_3d_img = VK_NULL_HANDLE;
    VkDeviceMemory dummy_3d_mem = VK_NULL_HANDLE;
    VkImageView dummy_3d_view = VK_NULL_HANDLE;
    VkSampler dummy_sampler = VK_NULL_HANDLE;

    // Per-frame dynamic ring buffer (one 128 MiB slice for each frame in flight + 64 KiB guard)
    static constexpr u32 kMaxFramesInFlight = TextureDecoder::kCommandBuffers;
    u32 frames_in_flight = 2u;  // All of them with `presenter`, which works on the last one until the next one is there
    u32 slots_made = 2u;        // The menu can bring `presenter` later
    static constexpr u64 kRingSliceSize = 128ULL * 1024ULL * 1024ULL;
    static constexpr u64 kRingTailGuard = 65536ULL;
    static constexpr u64 kReadbackBufSize = 12ULL * 1024ULL * 1024ULL;
    VkBuffer ring_buf = VK_NULL_HANDLE;
    VkDeviceMemory ring_mem = VK_NULL_HANDLE;
    u8* ring_mapped = nullptr;
    u64 ring_slice_base = 65536ULL;
    u64 ring_slice_end = kRingSliceSize;
    u64 ring_cursor = 65536ULL;  // [0..65535] is always zeroed dummy UBO / VB!

    struct PendingReadback {
        u64 src_buf_off = 0;
        u64 dst_cpu_va = 0;
        u32 width = 0;
        u32 height = 0;
        u32 bpp = 4;
        u32 dst_stride = 0;
    };

    // NVN samples-passed counter, emulated with occlusion queries. A report sums the query segments recorded
    // since the last ResetCounter and is written to guest memory once the slot's fence has signaled.
    static constexpr u32 kNvnCounterSamplesPassed = 1u;
    static constexpr u64 kNvnCounterReportSize = 16u;  // {u64 value, u64 timestamp}
    static constexpr u32 kMaxOcclusionQueries = 256u;  // per submission before a mid-submit flush
    struct PendingCounter {
        u64 dst_cpu_va = 0;
        u64 base = 0;  // samples counted before the last mid-submit flush
        u32 first_query = 0;
        u32 num_queries = 0;
    };

    struct FrameSlot {
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        VkCommandBuffer present_cmd = VK_NULL_HANDLE;
        VkFence cmd_fence = VK_NULL_HANDLE;
        VkFence results_fence = VK_NULL_HANDLE;  // With `presenter`: drawn once, so what the game reads from it is there
        VkFence present_fence = VK_NULL_HANDLE;
        // With an upscaler: what is drawn after it, and what submit_open() needs
        VkCommandBuffer after_cmd = VK_NULL_HANDLE, before_cmd = VK_NULL_HANDLE, between_cmd = VK_NULL_HANDLE;
        VkCommandBuffer spare_cmd = VK_NULL_HANDLE;  // Takes turns with cmd when submit_commands uploads many textures
        VkFence spare_fence = VK_NULL_HANDLE;
        VkSemaphore img_avail_sem = VK_NULL_HANDLE;
        VkDescriptorPool ubo_pool = VK_NULL_HANDLE;
        VkBuffer readback_buf = VK_NULL_HANDLE;
        VkDeviceMemory readback_mem = VK_NULL_HANDLE;
        u8* readback_mapped = nullptr;
        u64 readback_cursor = 0;
        std::vector<PendingReadback> pending_readbacks;
        VkQueryPool query_pool = VK_NULL_HANDLE;
        std::array<PictureScale, kMaxOcclusionQueries> query_scales{};  // Of the pictures drawn during each query
        std::vector<PendingCounter> pending_counters;
        u64 ring_base = 65536ULL;
        u64 ring_end = kRingSliceSize;
        u64 submit_serial = 0;  // Last submission that used cmd_fence
    };
    std::array<FrameSlot, kMaxFramesInFlight> frame_slots{};
    u32 cur_slot = 0;

    // NVNsync -> the submission it was fenced after. The game waits on these before rewriting vertex data
    // that the GPU reads straight from guest memory (see imported_pool_buffer).
    struct SyncPoint {
        u32 slot = 0;
        u64 serial = 0;
    };
    std::unordered_map<u64, SyncPoint> syncs;
    SyncPoint last_submit{};
    std::vector<VkSemaphore> render_done_sems;
    // Only with more pictures per second than the game: the picture is then not drawn when the game says so, but handed over
    // with nvnQueuePresentTexture.
    struct UpscalerLibrary {
        std::unique_ptr<Upscaler> loaded;  // It stays after its first use, because starting it can take seconds
        bool can_start = false;            // The device was made for it, and so were the layouts
    };
    std::array<UpscalerLibrary, std::size(platform::kUpscalers)> upscalers;  // By platform::Upscaler
    UpscalerLibrary& library_of(platform::Upscaler which) { return upscalers[static_cast<usize>(which)]; }
    Upscaler* upscaler = nullptr;  // The one that is on, which is the library of `scene_upscaler`
    SceneUpscaler scene_upscaler;
    std::unique_ptr<PicturePresenter> presenter;  // With more pictures than the game makes, and always with an upscaler
    GamePicture handed_over;
    struct LayoutBefore { VkImageBacking* backing; GamePicture::Image image; };
    std::vector<LayoutBefore> layouts_before;
    u64 picture_serial = 0;
    u64 given_serial = 0;  // The last submission that `presenter` got

    std::chrono::steady_clock::time_point next_present_deadline{};
    bool has_present_deadline = false;

    // Bindless slot mirror (slot -> NvnTexture* + binding for layout barrier tracking before draws!)
    std::array<NvnTexture*, kMaxBindlessTextures> bound_tex_slots{};
    std::array<VkImageView, kMaxBindlessTextures> bound_tex_views{};
    std::array<u32, kMaxBindlessTextures> bound_tex_binding{};
    std::vector<std::optional<PackedTextureView>> bound_tex_kinds{kMaxBindlessTextures};  // The part of the texture that the game chose
    std::array<VkSampler, kMaxBindlessSamplers> bound_smp_slots{};
    static u32 handle_tex_slot(u64 handle) { return static_cast<u32>(handle) & (kMaxBindlessTextures - 1u); }
    static u32 handle_smp_slot(u64 handle) { return (static_cast<u32>(handle) >> 20) & (kMaxBindlessSamplers - 1u); }
    float anisotropy = 1.0f;
    u32 next_sharp_slot = kFirstSharpSampler;
    std::array<u32, kMaxBindlessSamplers> sharp_slots{};  // For each sampler ID, the one with more anisotropic filtering or 0
    // For an upscaler, the textures of a smaller scene keep the detail that they have in the finished size
    float texture_bias() const { return std::min(0.0f, std::log2(static_cast<float>(scene_scale.height) / static_cast<float>(screen_scale.height))); }

    // The game uses the same samplers for the textures of the world, the shadows and the effects of the whole screen. Only the
    // first ones get more anisotropic filtering, because the others would change. `solid` ones can also get the filter of the
    // shaders for what is drawn larger than it is. Smoke, sparks and light are larger still, but have nothing to make sharper.
    u64 sharp_handle(u64 handle, bool solid = false) const {
        const u32 slot = sharp_slots[handle_smp_slot(handle)];
        if (slot == 0 && !solid) return handle;
        const NvnTexture* t = bound_tex_slots[handle_tex_slot(handle)];
        if (!t || !t->has_packaged || t->levels < 2 || t->is_depth) return handle;
        if (slot != 0) handle = (handle & ~(u64{kMaxBindlessSamplers - 1u} << 20)) | (u64{slot} << 20);
        constexpr u32 kSmallest = 64;  // Less is a color or a gradient
        if (solid && t->target == 1 && std::max(t->width, t->height) >= kSmallest) handle |= kSharperTexture;
        return handle;
    }

    platform::HudQuality hud_quality = platform::HudQuality::Original;
    u32 hud_times = 0;  // How much larger its pictures are made, or 0 when they are not
    std::array<u32, kMaxBindlessSamplers> smooth_slots{};  // For each sampler ID, the one that is smooth between pixels or 0
    std::vector<std::pair<VkSamplerCreateInfo, VkSampler>> smooth_samplers;
    std::vector<u32> smooth_ids;  // Of each of them

    // Samplers of the game that only differ in what this changes share one
    u32 smooth_sampler(VkSamplerCreateInfo sci) {
        sci.magFilter = sci.minFilter = VK_FILTER_LINEAR;
        sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        sci.anisotropyEnable = VK_FALSE;
        sci.maxAnisotropy = 1.0f;
        sci.mipLodBias -= 0.5f;  // Of the larger pictures. Most are drawn a little smaller than they are, and stay sharper with it.
        sci.maxLod = VK_LOD_CLAMP_NONE;
        for (std::size_t i = 0; i < smooth_samplers.size(); ++i) {
            const VkSamplerCreateInfo& s = smooth_samplers[i].first;
            if (s.addressModeU == sci.addressModeU && s.addressModeV == sci.addressModeV && s.addressModeW == sci.addressModeW &&
                s.mipLodBias == sci.mipLodBias && s.minLod == sci.minLod && s.borderColor == sci.borderColor) return smooth_ids[i];
        }
        VkSampler sampler = VK_NULL_HANDLE;
        if (next_sharp_slot >= kMaxBindlessSamplers || vkCreateSampler(vk.device(), &sci, nullptr, &sampler) != VK_SUCCESS) return 0;
        smooth_samplers.push_back({sci, sampler});
        smooth_ids.push_back(next_sharp_slot);
        write_sampler_slot(next_sharp_slot, sampler);
        return next_sharp_slot++;
    }

    // What the options make of a sampler of the game. No draw can be using what it had.
    void make_versions(NvnSampler& s) {
        VkSamplerCreateInfo sci = s.original;
        const bool any_nearest = sci.magFilter == VK_FILTER_NEAREST || sci.minFilter == VK_FILTER_NEAREST;
        const bool for_interface = hud_quality == platform::HudQuality::Enhanced || (hud_quality == platform::HudQuality::Smooth && any_nearest);
        s.smooth_slot = for_interface && !sci.compareEnable ? smooth_sampler(sci) : 0;
        if (s.sharp != VK_NULL_HANDLE) vkDestroySampler(vk.device(), std::exchange(s.sharp, VK_NULL_HANDLE), nullptr);
        const bool filters_more = anisotropy > sci.maxAnisotropy;
        const float bias = texture_bias();
        if (!s.between_levels || sci.compareEnable || !(filters_more || bias < 0)) return;
        if (s.sharp_slot == 0 && next_sharp_slot >= kMaxBindlessSamplers) return;
        if (filters_more) {
            sci.anisotropyEnable = VK_TRUE;
            sci.maxAnisotropy = anisotropy;
        }
        sci.mipLodBias += bias;
        if (vkCreateSampler(vk.device(), &sci, nullptr, &s.sharp) != VK_SUCCESS) {
            s.sharp = VK_NULL_HANDLE;
            return;
        }
        if (s.sharp_slot == 0) s.sharp_slot = next_sharp_slot++;
        write_sampler_slot(s.sharp_slot, s.sharp);
    }
    void make_samplers_again() {
        wait_idle();
        std::unordered_map<VkSampler, const NvnSampler*> by_original;
        for (auto& [_, s] : samplers) {
            make_versions(s);
            by_original[s.sampler] = &s;
        }
        for (u32 i = 0; i < kMaxBindlessSamplers; ++i) {
            const auto s = by_original.find(bound_smp_slots[i]);
            if (s == by_original.end()) continue;
            sharp_slots[i] = s->second->slot_of_sharp();
            smooth_slots[i] = s->second->smooth_slot;
        }
    }

    // The pictures of the interface that come with the game
    static bool can_be_larger(const NvnTexture& t) {
        if (!t.has_packaged || t.levels != 1 || t.target != 1 || !t.backing || t.backing->is_gpu_written) return false;
        switch (t.vk_format) {
            case VK_FORMAT_R8G8B8A8_UNORM: case VK_FORMAT_BC1_RGB_UNORM_BLOCK: case VK_FORMAT_BC1_RGBA_UNORM_BLOCK:
            case VK_FORMAT_BC2_UNORM_BLOCK: case VK_FORMAT_BC3_UNORM_BLOCK: case VK_FORMAT_BC7_UNORM_BLOCK: return true;
            default: return false;
        }
    }

    // The picture with the buttons is always drawn larger than the one of the game, also when the rest of the interface is not
    u32 buttons_sampler = 0;
    platform::ButtonSet buttons_now = platform::ButtonSet::Switch;  // In this submission
    u64 shown_handle(u64 handle, bool of_interface, bool solid) {
        const u32 id = handle_tex_slot(handle);
        if (button_pictures.started() && bound_tex_slots[id] && bound_tex_binding[id] == 0) {
            const u32 place = button_pictures.place(bound_tex_slots[id]->tex_va, buttons_now);
            if (place != LargerPictures::kNone) return u64{buttons_sampler} << 20 | (kFirstLargerPicture + place);
        }
        return of_interface ? interface_handle(handle) : sharp_handle(handle, solid);
    }

    // Before the draws of a submission
    void prepare_buttons() {
        if (!button_pictures.started()) return;
        buttons_now = platform::input_button_set(nvn_config().button_icons);
        const rt::ButtonPicture picture = rt::button_picture();
        const auto t = textures.find(picture.texture);
        if (t == textures.end() || !can_be_larger(t->second) || t->second.width != rt::kButtonPictureSize || t->second.height != rt::kButtonPictureSize) return;
        if (button_pictures.is_new(picture)) wait_idle();
        button_pictures.prepare(picture, {t->second.sample_view, rt::kButtonPictureSize, rt::kButtonPictureSize}, last_submit.serial + 1);
    }

    // The game shows some pieces of its interface without smoothing between pixels, which is not seen at the size it was made for.
    u64 interface_handle(u64 handle) {
        const u32 sampler = smooth_slots[handle_smp_slot(handle)], id = handle_tex_slot(handle);
        const NvnTexture* t = bound_tex_slots[id];
        if (sampler == 0 || !t || !t->has_packaged || (t->levels > 1 && sharp_slots[handle_smp_slot(handle)] != 0)) return sharp_handle(handle);
        u64 changed = (handle & ~(u64{kMaxBindlessSamplers - 1u} << 20)) | (u64{sampler} << 20);
        if (hud_quality == platform::HudQuality::Enhanced && can_be_larger(*t) && bound_tex_binding[id] == 0) {
            const u32 place = larger_pictures.find(t->tex_va, {bound_tex_views[id], t->width, t->height}, last_submit.serial + 1);
            if (place != LargerPictures::kNone) changed = (changed & ~u64{kMaxBindlessTextures - 1u}) | (kFirstLargerPicture + place);
        }
        return changed;
    }

    void write_picture_slot(u32 place, VkImageView view, u32 binding = 0) {
        const VkDescriptorImageInfo ii{VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        auto w = vk_init<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
        w.dstSet = bindless_set;
        w.dstBinding = binding;
        w.dstArrayElement = place;
        w.descriptorCount = 1;
        w.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        w.pImageInfo = &ii;
        vkUpdateDescriptorSets(vk.device(), 1, &w, 0, nullptr);
    }

    // An image of ours, or null if there is no memory for it
    std::unique_ptr<VkImageBacking> make_picture(VkFormat format, VkExtent2D size, VkImageUsageFlags usage, u32 levels = 1, u32 layers = 1) {
        auto bk = std::make_unique<VkImageBacking>();
        auto ici = vk_init<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.format = format;
        ici.extent = {size.width, size.height, 1};
        ici.mipLevels = levels;
        ici.arrayLayers = layers;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.usage = usage;
        if (vkCreateImage(vk.device(), &ici, nullptr, &bk->image) != VK_SUCCESS) return nullptr;
        bk->dev = vk.device();
        bk->pool = &image_memory;
        bk->format = format;
        VkMemoryRequirements req{};
        vkGetImageMemoryRequirements(bk->dev, bk->image, &req);
        bk->memory = image_memory.allocate(vk, req, false);
        if (bk->memory.memory == VK_NULL_HANDLE) return nullptr;
        vkBindImageMemory(bk->dev, bk->image, bk->memory.memory, bk->memory.offset);
        return bk;
    }

    // The place of its copy, or kCutPictures if there is none to have. The game draws to two scenes by turns, so two copies are
    // enough, and more are only made for a draw that needs them at once. The one that was not used for longer goes to another scene.
    u32 cut_picture(const NvnTexture& scene) {
        u32 place = kCutPictures, count = 0;
        for (; count < kCutPictures && cut_pictures[count].backing; ++count) {
            CutPicture& cut = cut_pictures[count];
            if (cut.of.lock() == scene.backing) {
                cut.last_draw = cut_draw;
                return count;
            }
            if (cut.last_draw != cut_draw && cut.backing->scale == scene.backing->scale &&
                (place == kCutPictures || cut.last_draw < cut_pictures[place].last_draw)) {
                place = count;
            }
        }
        if (count < std::min(2u, most_cut_pictures) || place == kCutPictures) place = count;
        if (place >= most_cut_pictures) return kCutPictures;
        CutPicture& cut = cut_pictures[place];
        if (!cut.backing) {
            constexpr VkFormat kFormat = VK_FORMAT_R8G8B8A8_UNORM;
            auto made = make_picture(kFormat, scaled_rect(scene.backing->scale, 0, 0, scene.width, scene.height).extent,
                                     VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
            if (!made) {
                most_cut_pictures = place;
                return kCutPictures;
            }
            made->scale = scene.backing->scale;
            cut.view = plain_view(made->image, kFormat);
            if (cut.view == VK_NULL_HANDLE) return kCutPictures;
            cut.backing = std::move(made);
            write_picture_slot(kFirstCutPicture + place, cut.view);
        }
        cut.of = scene.backing;
        cut.last_draw = cut_draw;
        scene.backing->cut_is_current = false;
        return place;
    }

    // Outside of a rendering
    void cut_again(VkCommandBuffer cmd, NvnTexture& scene, CutPicture& picture) {
        VkImageBacking& cut = *picture.backing;
        transition_tex(cmd, scene, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        transition_raw(cmd, cut.image, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, cut.layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        const VkExtent2D size = scaled_rect(cut.scale, 0, 0, scene.width, scene.height).extent;
        VkImageBlit whole{};
        whole.srcSubresource = whole.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        whole.srcOffsets[1] = whole.dstOffsets[1] = {static_cast<i32>(size.width), static_cast<i32>(size.height), 1};
        vkCmdBlitImage(cmd, scene.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, cut.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &whole,
                       VK_FILTER_NEAREST);
        cut.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        transition_raw(cmd, cut.image, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, cut.layout);
        scene.backing->cut_is_current = true;
        picture.made_in = picture_serial;
    }

    // `presenter` draws the same picture again, which has to find the copies that it began with, also when another scene got their place
    void bring_back_cuts(VkCommandBuffer cmd) {
        for (CutPicture& cut : cut_pictures) {
            if (cut.earlier.serial != picture_serial || cut.made_in != picture_serial) continue;
            const auto backing = cut.earlier.scene.lock();
            if (!backing || backing == cut.of.lock() || backing->scale != cut.backing->scale) continue;
            NvnTexture scene;
            scene.width = cut.earlier.width;
            scene.height = cut.earlier.height;
            scene.image = backing->image;
            scene.backing = backing;
            cut_again(cmd, scene, cut);
            cut.of = backing;
        }
    }

    // Where the light of this copy of the finished picture still is, or null
    static std::shared_ptr<VkImageBacking> light_behind(const NvnTexture& t) {
        if (!t.backing || t.backing->light.changes != t.backing->changes) return nullptr;
        auto in = t.backing->light.in.lock();
        return in && in->changes == t.backing->light.its_changes ? in : nullptr;
    }

    static void set_light_behind(VkImageBacking& copy, const std::shared_ptr<VkImageBacking>& in) { copy.light = {in, in->changes, copy.changes}; }

    bool has_light_picture(const NvnTexture& finished) { return has_picture_like(finished, light_picture, no_light_picture); }
    bool has_held_picture(const NvnTexture& finished) { return has_picture_like(finished, held_picture, no_held_picture); }

    // The size of a finished picture
    bool has_picture_like(const NvnTexture& finished, NvnTexture& picture, bool& missing) {
        if (picture.backing && picture.backing->scale == finished.backing->scale) return true;
        if (picture.backing || missing) return false;
        missing = !make_light_picture(picture, finished.width, finished.height, finished.backing->scale);
        return !missing;
    }

    bool make_light_picture(NvnTexture& picture, u32 width, u32 height, PictureScale scale) {
        std::shared_ptr<VkImageBacking> made =
            make_picture(LightOutput::kPicture, scaled_rect(scale, 0, 0, width, height).extent,
                         VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                             VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        if (!made) return false;
        made->scale = scale;
        picture.attach_view = plain_view(made->image, LightOutput::kPicture);
        if (picture.attach_view == VK_NULL_HANDLE) return false;
        picture.width = width;
        picture.height = height;
        picture.vk_format = LightOutput::kPicture;
        picture.more_light = true;
        picture.image = made->image;
        picture.backing = std::move(made);
        return true;
    }

    VkImageView plain_view(VkImage image, VkFormat format) {
        auto ivci = vk_init<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
        ivci.image = image;
        ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ivci.format = format;
        ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkImageView view = VK_NULL_HANDLE;
        return vkCreateImageView(vk.device(), &ivci, nullptr, &view) == VK_SUCCESS ? view : VK_NULL_HANDLE;
    }

    // Copies a finished picture to one of the two. Outside of a rendering.
    void keep_light(VkCommandBuffer cmd, const std::shared_ptr<VkImageBacking>& finished, NvnTexture& picture) {
        NvnTexture from;
        from.backing = finished;
        transition_tex(cmd, from, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        transition_tex(cmd, picture, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, true);
        VkImageCopy all{};
        all.srcSubresource = all.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        const VkExtent2D size = scaled_rect(finished->scale, 0, 0, picture.width, picture.height).extent;
        all.extent = {size.width, size.height, 1};
        vkCmdCopyImage(cmd, finished->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, picture.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &all);
    }

    // Whether the game goes on showing this copy of the finished picture after it. From one shot of a cutscene to the next it does so
    // with the end of the first, and makes that copy only once, after those that it makes again in every picture.
    bool is_held_copy(VkImageBacking& copy) {
        constexpr u32 kFew = 8;
        const u64 now = frame_count.load(std::memory_order_relaxed) - (redraws ? 1 : 0);
        if (!redraws) {
            copy.copies = now - copy.copied_in <= 2 ? copy.copies + 1 : 1;
            copy.copied_in = now;
        }
        if (copy.copies > kFew) usual_copy_in = now;
        return copy.copies <= kFew && usual_copy_in == now;
    }

    // Where shaders find a finished picture or one of the two, or 0
    u32 light_place(const std::shared_ptr<VkImageBacking>& light) {
        LightPlace* free = nullptr;
        for (LightPlace& place : light_places) {
            const auto of = place.of.lock();
            if (of == light) return kFirstCutPicture + static_cast<u32>(&place - light_places.data());
            if (!of) free = &place;
        }
        if (!free) return 0;
        if (free->view != VK_NULL_HANDLE) {  // Of a picture that the game has destroyed
            wait_idle();
            vkDestroyImageView(vk.device(), free->view, nullptr);
        }
        free->view = plain_view(light->image, LightOutput::kPicture);
        if (free->view == VK_NULL_HANDLE) return 0;
        free->of = light;
        const u32 id = kFirstCutPicture + static_cast<u32>(free - light_places.data());
        write_picture_slot(id, free->view);
        return id;
    }

    bool start_larger_pictures(u32 times, VkDeviceSize most) {
        const auto show = [this](u32 place, VkImage, VkImageView view) { write_picture_slot(kFirstLargerPicture + place, view); };
        return larger_pictures.start(vk, image_memory, times, most, kMaxBindlessTextures - kFirstLargerPicture, show);
    }

    // The one that makes sense for the size of the picture, and `hud_times`
    std::pair<platform::HudQuality, u32> hud_wanted() const {
        using platform::HudQuality;
        HudQuality quality = nvn_config().hud_quality;
        if (quality == HudQuality::Enhanced && screen_scale.factor() <= 1.0f) quality = HudQuality::Smooth;
        const bool larger = quality == HudQuality::Enhanced || nvn_config().button_icons != platform::ButtonIcons::Original;
        return {quality, larger ? std::clamp(static_cast<u32>(std::ceil(screen_scale.factor())), 2u, 4u) : 0u};
    }

    void start_hud_quality() {
        using platform::ButtonIcons, platform::ButtonSet, platform::HudQuality;
        std::tie(hud_quality, hud_times) = hud_wanted();
        const u32 times = hud_times;
        const char* why = hud_quality != nvn_config().hud_quality ? ", because its pictures already have the size of the internal resolution" : "";
        const ButtonIcons icons = nvn_config().button_icons;
        rt::g_game_options.other_buttons = false;
        if (times > 0) {
            const VkDeviceSize most = std::clamp<VkDeviceSize>(vk.card_memory() / 16, 256u << 20, 2048u << 20);
            const bool started = start_larger_pictures(times, most);
            if (!started && hud_quality == HudQuality::Enhanced) {
                hud_quality = HudQuality::Smooth;
                why = ", because this graphics card cannot make its pictures larger";
            }
            if (icons != ButtonIcons::Original) {
                std::vector<ButtonSet> sets;
                if (icons == ButtonIcons::Auto) sets.push_back(ButtonSet::Switch);
                if (icons == ButtonIcons::Auto || icons == ButtonIcons::Keyboard) sets.insert(sets.end(), {ButtonSet::Keyboard, ButtonSet::KeyboardInMenu});
                if (icons == ButtonIcons::Auto || icons == ButtonIcons::PlayStation) sets.push_back(ButtonSet::PlayStation);
                if (icons == ButtonIcons::Auto || icons == ButtonIcons::Xbox) sets.push_back(ButtonSet::Xbox);
                auto sci = vk_init<VkSamplerCreateInfo>(VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO);
                sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
                buttons_sampler = started ? smooth_sampler(sci) : 0;
                if (buttons_sampler != 0) {
                    button_pictures.start(vk, larger_pictures, times, std::move(sets));
                    rt::g_game_options.other_buttons = true;
                }
                constexpr const char* kNames[] = {"original", "auto", "keyboard", "PlayStation", "Xbox"};
                std::fprintf(stderr, "[b2_gfx] Button icons: %s\n", buttons_sampler != 0 ? kNames[static_cast<u32>(icons)] : "original, because this graphics card cannot make others");
            }
        }
        if (hud_quality != HudQuality::Original) std::fprintf(stderr, "[b2_gfx] HUD quality: %s%s\n", hud_quality == HudQuality::Smooth ? "smooth" : "enhanced", why);
    }

    // The screens that the game already made get the buttons that the options have now. True if there was something to change.
    bool change_buttons() {
        if (!rt::signs_are_old() || button_pictures.has_work()) return false;
        rt::find_signs_again();
        return true;
    }

    void restart_hud_quality() {
        wait_idle();
        larger_pictures.stop();
        button_pictures.stop();
        start_hud_quality();
    }

    void write_sampler_slot(u32 slot, VkSampler sampler) {
        const VkDescriptorImageInfo ii{sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
        auto w = vk_init<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
        w.dstSet = bindless_set;
        w.dstBinding = 1;
        w.dstArrayElement = slot;
        w.descriptorCount = 1;
        w.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
        w.pImageInfo = &ii;
        vkUpdateDescriptorSets(vk.device(), 1, &w, 0, nullptr);
    }

    // Resource registries
    std::unordered_map<u64, NvnMemPoolBuilder> pool_builders;
    std::unordered_map<u64, NvnMemPool> pools;
    std::map<u64, u64> gpu_range_to_pool;  // gpu_va -> pool_va
    std::unordered_map<u64, NvnBufBuilder> buf_builders;
    std::unordered_map<u64, NvnTexBuilder> tex_builders;
    std::unordered_map<u64, NvnTexture> textures;
    std::unordered_map<BackingKey, std::weak_ptr<VkImageBacking>, BackingKeyHash> backing_cache;
    std::unordered_map<u64, std::vector<u64>> pool_textures;  // pool_va -> list of tex_va in that pool
    std::vector<TextureRows> pending_rows;
    std::vector<std::pair<NvnTexture*, u64>> blocks_to_decode;  // For `texture_decoder`, and where they will be in the ring buffer
    u64 decoded_bytes = 0;                                      // In this submission
    std::vector<u64> dirty_tex_queue;                         // tex_va pending CPU deswizzle/upload
    std::unordered_map<u64, NvnSamplerBuilder> smp_builders;
    std::unordered_map<u64, NvnSampler> samplers;
    std::unordered_map<u64, NvnProgram> programs;
    std::unordered_map<u64, NvnWindow> windows;
    std::unordered_map<u64, NvnWindow> win_builders;
    static constexpr std::size_t kCbCacheSlots = 32;
    struct CbCacheEntry {
        std::atomic<u64> va{0};
        std::atomic<NvnCommandBuffer*> ptr{nullptr};
    };
    std::array<CbCacheEntry, kCbCacheSlots> cb_cache{};
    std::unordered_map<u64, std::unique_ptr<NvnCommandBuffer>> cmd_bufs;
    std::unordered_map<u64, NvnCommandList> submitted_handles;
    u64 next_cmd_handle = 1;
    std::atomic<u64> next_gpu_addr{0x200000000ULL};

    NvnCommandBuffer* get_cmd_buf(u64 cb_va) {
        for (std::size_t i = 0; i < kCbCacheSlots; ++i) {
            if (cb_cache[i].va.load(std::memory_order_acquire) == cb_va) {
                NvnCommandBuffer* p = cb_cache[i].ptr.load(std::memory_order_acquire);
                if (p) return p;
            }
        }
        std::lock_guard<std::mutex> lk(mtx);
        auto& up = cmd_bufs[cb_va];
        if (!up) {
            up = std::make_unique<NvnCommandBuffer>();
            up->list.cmds.reserve(8192);
            up->list.vas_pool.reserve(4096);
            up->list.vss_pool.reserve(4096);
            up->list.rt_payloads.reserve(128);
            up->list.copy_payloads.reserve(64);
        }
        NvnCommandBuffer* raw = up.get();
        for (std::size_t i = 0; i < kCbCacheSlots; ++i) {
            if (cb_cache[i].va.load(std::memory_order_relaxed) == 0ULL) {
                cb_cache[i].ptr.store(raw, std::memory_order_release);
                cb_cache[i].va.store(cb_va, std::memory_order_release);
                break;
            }
        }
        return raw;
    }

    // Shader & Pipeline caches
    std::unordered_map<u64, VkShaderModule> shader_mod_cache;
    std::unordered_map<VkShaderModule, u64> shader_mod_hashes;
    std::unordered_map<PipelineKey, VkPipeline, PipelineKeyHash> pipeline_cache;
    ShaderParts shader_parts;                 // Only used with vk.has_pipeline_library()
    std::vector<VkPipeline> interface_parts;  // Vertex input + color output of each linked pipeline

    // Counters & lightweight per-50-frame profiler
    std::atomic<u64> frame_count{0};
    std::atomic<u64> draw_count{0};
    std::atomic<u64> shader_count{0};
    u32 tex_layout_log_count = 0;

    using SteadyClock = std::chrono::steady_clock;
    SteadyClock::time_point prof_window_start{};
    u64 prof_frames = 0;
    u64 prof_submits = 0;
    u64 prof_flushes = 0;
    u64 prof_draws_prev = 0;
    u64 prof_ring_bytes = 0;
    u64 prof_shown_prev = 0, prof_early_prev = 0;
    double prof_submit_ms = 0.0;
    double prof_wait_ms = 0.0;
    double prof_tex_ms = 0.0;
    double prof_desc_ms = 0.0;
    double prof_present_ms = 0.0;
    double prof_flush_ms = 0.0;

    // -------------------------------------------------------------------------
    // Init & Shutdown
    // -------------------------------------------------------------------------
    // Without graphics there is no game: tells the player why and closes it.
    [[noreturn]] void start_failed(const std::string& message) {
        vk.show_error(message);
        std::_Exit(1);
    }

    // The largest sizes of the pictures that this graphics card can do, up to the ones of the options
    void choose_sizes() {
        const auto& cfg = nvn_config();
        const VkPhysicalDeviceLimits& limits = vk.limits();
        const u32 widest = std::min({limits.maxImageDimension2D, limits.maxFramebufferWidth, limits.maxViewportDimensions[0]});
        const u32 pictures = screen_pictures(cfg.hdr != platform::Hdr::Off, cfg.hdr_highlights) +
                             (cfg.ambient_occlusion != platform::AmbientOcclusion::Off ? AmbientOcclusion::pictures_for(cfg.internal_height) : 0) +
                             (upscaler ? kUpscalerPictures : 0);
        screen_scale = largest_internal_size(cfg.internal_height, picture_shape, widest, vk.card_memory(), pictures);
        scene_scale = screen_scale;
        if (upscaler) {
            const float ratio = Upscaler::ratio(cfg.upscaler_quality);
            scene_scale = {static_cast<u32>(std::lround(static_cast<float>(screen_scale.width) / ratio)), static_cast<u32>(std::lround(static_cast<float>(screen_scale.height) / ratio))};
        }
        rt::g_game_options.wider = screen_scale.wide() ? screen_scale.wider() : 1.0f;

        const u32 tallest = std::min({limits.maxImageDimension2D, limits.maxFramebufferHeight, limits.maxViewportDimensions[1]});
        const u32 times = std::clamp(tallest / kShadowHeight, 1u, std::max(cfg.shadow_scale, 1u));
        shadow_scale = {kGameWidth * times, kGameHeight * times};
        rt::g_game_options.shadow_resolution = static_cast<float>(times);
    }
    void say_resolution() const {
        std::fprintf(stderr, "[b2_gfx] Internal resolution: %ux%u%s\n", screen_scale.width, screen_scale.height,
                     screen_scale.height < nvn_config().internal_height ? ", the most this graphics card can do" : "");
    }
    void say_shadow_resolution() const {
        const u32 times = shadow_scale.height / kGameHeight;
        std::fprintf(stderr, "[b2_gfx] Shadow resolution: %ux%s\n", times, times < nvn_config().shadow_scale ? ", the most this graphics card can do" : "");
    }

    void choose_anisotropy() {
        anisotropy = vk.features().samplerAnisotropy ? std::min(static_cast<float>(nvn_config().anisotropy), vk.limits().maxSamplerAnisotropy) : 1.0f;
    }
    void say_anisotropy() const {
        std::fprintf(stderr, "[b2_gfx] Anisotropic filtering: %.0fx%s\n", anisotropy, anisotropy < static_cast<float>(nvn_config().anisotropy) ? ", the most this graphics card can do" : "");
    }

    PictureShape wanted_shape() const {
        const auto& cfg = nvn_config();
        if (cfg.shape_width != 0) return {cfg.shape_width, cfg.shape_height};
        return shape_of_screen(vk.swapchain_extent().width, vk.swapchain_extent().height);
    }

    void ensure_init() {
        if (initialized) return;
        const auto& cfg = nvn_config();
        const bool has_menu = cfg.settings && !cfg.headless;  // What it can turn on needs its room from the start
        VkContextConfig vcfg{};
        vcfg.window_mode = cfg.window_mode;
        vcfg.width = cfg.width;
        vcfg.height = cfg.height;
        vcfg.monitor = cfg.monitor;
        vcfg.vsync = cfg.vsync;
        vcfg.every_picture = cfg.frame_rate != kGameFrameRate || cfg.upscaler != platform::Upscaler::Off;
        vcfg.hdr = cfg.hdr;
        vcfg.hdr_peak = cfg.hdr_peak;
        vcfg.hdr_picture = cfg.hdr_picture;
        vcfg.hdr_hud = cfg.hdr_hud;
        vcfg.hdr_srgb_gamma = cfg.hdr_srgb_gamma;
        vcfg.headless = cfg.headless;
        vcfg.enable_validation = cfg.vk_validation;

        // The menu can turn on every one whose file is there
        std::array<std::string, std::size(platform::kUpscalers)> why_not_upscaled;
        const auto load_upscaler = [&](platform::Upscaler which) {
            auto& library = library_of(which).loaded;
            library = Upscaler::load(which, cfg.upscaler_folder, why_not_upscaled[static_cast<usize>(which)]);
            if (library) vcfg.upscalers.push_back(library.get());
        };
        if (cfg.upscaler != platform::Upscaler::Off) load_upscaler(cfg.upscaler);
        for (const platform::UpscalerFile& file : platform::kUpscalerFiles) {
            std::error_code ec;
            if (has_menu && file.which != cfg.upscaler && std::filesystem::exists(cfg.upscaler_folder / file.name, ec)) load_upscaler(file.which);
        }

        std::string err;
        if (!vk.init(vcfg, err)) start_failed(err);
        menu::Running running{.upscaler_folder = cfg.upscaler_folder};
        bool can_upscale = false;
        for (const platform::UpscalerFile& file : platform::kUpscalerFiles) {
            UpscalerLibrary& u = library_of(file.which);
            std::string& why = why_not_upscaled[static_cast<usize>(file.which)];
            u.can_start = u.loaded && vk.can_run(*u.loaded) && limits_for_upscaler(vk.limits());
            if (u.loaded && !u.can_start) why = "this graphics card or its driver cannot run it";
            if (!u.can_start || file.which != cfg.upscaler) u.loaded.reset();
            can_upscale |= u.can_start;
            std::error_code ec;
            if (u.can_start) running.upscalers[static_cast<usize>(file.which)] = menu::UpscalerState::Ready;
            else if (!why.empty() && std::filesystem::exists(cfg.upscaler_folder / file.name, ec)) {
                running.upscalers[static_cast<usize>(file.which)] = menu::UpscalerState::CannotRun;
                if (file.which != cfg.upscaler) std::fprintf(stderr, "[b2_gfx] %s cannot be turned on, because %s\n", std::string(file.label).c_str(), why.c_str());
            }
        }
        upscaler = library_of(cfg.upscaler).loaded.get();
        picture_shape = wanted_shape();
        choose_sizes();
        if (screen_scale != PictureScale{}) say_resolution();
        if (cfg.shadow_scale > 1) say_shadow_resolution();
        choose_anisotropy();
        if (cfg.anisotropy > 1) say_anisotropy();

        VkDevice dev = vk.device();
        const auto need = [&](VkResult r, const char* what) {
            if (r != VK_SUCCESS) start_failed("The graphics card \"" + vk.device_name() + "\" could not reserve the " + what +
                                              " (error " + std::to_string(r) + ").\n\nClose other programs and try again.");
        };

        // 1. Set 0 (VS) & Set 1 (FS) layouts: 15 UBO bindings (bindings 2..16). Each is for its own stage only, because
        // many cards take no more than 15 per stage.
        for (u32 set = 0; set < 2; ++set) {
            std::array<VkDescriptorSetLayoutBinding, kUniformBuffersPerStage> binds{};
            for (u32 i = 0; i < binds.size(); ++i) {
                binds[i].binding = 2u + i;
                binds[i].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
                binds[i].descriptorCount = 1;
                binds[i].stageFlags = (set == 0) ? VK_SHADER_STAGE_VERTEX_BIT : VK_SHADER_STAGE_FRAGMENT_BIT;
            }
            auto ci = vk_init<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
            ci.bindingCount = static_cast<u32>(binds.size());
            ci.pBindings = binds.data();
            need(vkCreateDescriptorSetLayout(dev, &ci, nullptr, &ubo_set_layouts[set]), "uniform buffer layout");
        }

        // 2. Set 2 layout: Bindless 0=texture2D[], 1=sampler[], 2=textureCube[], 3=texture2DArray[], 4=texture3D[]
        {
            VkDescriptorSetLayoutBinding binds[6]{};
            binds[0] = {0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kMaxBindlessTextures, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
            binds[1] = {1, VK_DESCRIPTOR_TYPE_SAMPLER, kMaxBindlessSamplers, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
            binds[2] = {2, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kMaxBindlessTextures, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
            binds[3] = {3, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kMaxBindlessTextures, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
            binds[4] = {4, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kMaxBindlessTextures, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};

            // The game registers new textures while the GPU still draws the previous frame with other ones
            constexpr VkDescriptorBindingFlags kBf =
                VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT |
                VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT;
            const VkDescriptorBindingFlags bflags[6] = {kBf, kBf, kBf, kBf, kBf, 0};
            binds[5] = {kShiftBinding, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr};
            auto bfci = vk_init<VkDescriptorSetLayoutBindingFlagsCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO);
            bfci.bindingCount = can_upscale ? 6 : 5;
            bfci.pBindingFlags = bflags;

            auto ci = vk_init<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
            ci.pNext = &bfci;
            ci.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
            ci.bindingCount = bfci.bindingCount;
            ci.pBindings = binds;
            need(vkCreateDescriptorSetLayout(dev, &ci, nullptr, &bindless_set_layout), "texture layout");
        }

        // 3. Shared VkPipelineLayout: [Set 0 (VS UBOs), Set 1 (FS UBOs), Set 2 (Bindless)] + PushValues, and kValuesBeforeSet for an upscaler
        {
            VkDescriptorSetLayout sets[] = {ubo_set_layouts[0], ubo_set_layouts[1], bindless_set_layout, ubo_set_layouts[0]};
            static_assert(kValuesBeforeSet == 3);
            VkPushConstantRange pcr{};
            pcr.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
            pcr.offset = 0;
            pcr.size = sizeof(PushValues);

            auto plci = vk_init<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
            plci.setLayoutCount = can_upscale ? 4 : 3;
            plci.pSetLayouts = sets;
            plci.pushConstantRangeCount = 1;
            plci.pPushConstantRanges = &pcr;
            need(vkCreatePipelineLayout(dev, &plci, nullptr, &pipeline_layout), "pipeline layout");
        }

        // 4. Bindless DescriptorPool & Set
        {
            VkDescriptorPoolSize sizes[3] = {
                {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kMaxBindlessTextures * 4u},
                {VK_DESCRIPTOR_TYPE_SAMPLER, kMaxBindlessSamplers},
                {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1},
            };
            auto dpci = vk_init<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
            dpci.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
            dpci.maxSets = 1;
            dpci.poolSizeCount = can_upscale ? 3 : 2;
            dpci.pPoolSizes = sizes;
            need(vkCreateDescriptorPool(dev, &dpci, nullptr, &bindless_pool), "texture list");

            auto dsai = vk_init<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
            dsai.descriptorPool = bindless_pool;
            dsai.descriptorSetCount = 1;
            dsai.pSetLayouts = &bindless_set_layout;
            need(vkAllocateDescriptorSets(dev, &dsai, &bindless_set), "texture list");
        }

        // 5. Per-slot UBO DescriptorPools
        if (cfg.frame_rate != kGameFrameRate || can_upscale || has_menu) slots_made = kMaxFramesInFlight;
        {
            VkDescriptorPoolSize sz{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 32768u * 15u};
            auto dpci = vk_init<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
            dpci.maxSets = 32768u;
            dpci.poolSizeCount = 1;
            dpci.pPoolSizes = &sz;
            for (u32 s = 0; s < slots_made; ++s) {
                need(vkCreateDescriptorPool(dev, &dpci, nullptr, &frame_slots[s].ubo_pool), "uniform buffer list");
            }
        }

        // 6. Dynamic Ring Buffer
        {
            auto bci = vk_init<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
            bci.size = slots_made * kRingSliceSize + kRingTailGuard;
            bci.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
                        VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                        VK_BUFFER_USAGE_TRANSFER_DST_BIT;
            if (cfg.gpu_texture_decoding || has_menu) bci.usage |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
            bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            need(vkCreateBuffer(dev, &bci, nullptr, &ring_buf), "buffer for the drawing data");

            VkMemoryRequirements req{};
            vkGetBufferMemoryRequirements(dev, ring_buf, &req);
            auto mai = vk_init<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
            mai.allocationSize = req.size;
            mai.memoryTypeIndex = vk.find_memory_type(
                req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
            need(vkAllocateMemory(dev, &mai, nullptr, &ring_mem), "memory for the drawing data");
            vkBindBufferMemory(dev, ring_buf, ring_mem, 0);
            need(vkMapMemory(dev, ring_mem, 0, VK_WHOLE_SIZE, 0, reinterpret_cast<void**>(&ring_mapped)), "memory for the drawing data");
            std::memset(ring_mapped, 0, 65536u);
        }

        // 7. Dummy 1x1x6 white 2D/Cube/2DArray image + 1x1x1 3D image & default linear sampler -> populate ALL bindless slots!
        {
            auto ici = vk_init<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
            ici.flags = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
            ici.imageType = VK_IMAGE_TYPE_2D;
            ici.format = VK_FORMAT_R8G8B8A8_UNORM;
            ici.extent = {1, 1, 1};
            ici.mipLevels = 1;
            ici.arrayLayers = 6;
            ici.samples = VK_SAMPLE_COUNT_1_BIT;
            ici.tiling = VK_IMAGE_TILING_OPTIMAL;
            ici.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
            ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            vkCreateImage(dev, &ici, nullptr, &dummy_img);

            VkMemoryRequirements req{};
            vkGetImageMemoryRequirements(dev, dummy_img, &req);
            auto mai = vk_init<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
            mai.allocationSize = req.size;
            mai.memoryTypeIndex = vk.find_memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            vkAllocateMemory(dev, &mai, nullptr, &dummy_img_mem);
            vkBindImageMemory(dev, dummy_img, dummy_img_mem, 0);

            auto ivci = vk_init<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
            ivci.image = dummy_img;
            ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
            ivci.format = VK_FORMAT_R8G8B8A8_UNORM;
            ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCreateImageView(dev, &ivci, nullptr, &dummy_img_view);

            ivci.viewType = VK_IMAGE_VIEW_TYPE_CUBE;
            ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 6};
            vkCreateImageView(dev, &ivci, nullptr, &dummy_cube_view);

            ivci.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
            ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCreateImageView(dev, &ivci, nullptr, &dummy_2darr_view);

            // Dummy 1x1x1 3D image
            auto ici3 = vk_init<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
            ici3.imageType = VK_IMAGE_TYPE_3D;
            ici3.format = VK_FORMAT_R8G8B8A8_UNORM;
            ici3.extent = {1, 1, 1};
            ici3.mipLevels = 1;
            ici3.arrayLayers = 1;
            ici3.samples = VK_SAMPLE_COUNT_1_BIT;
            ici3.tiling = VK_IMAGE_TILING_OPTIMAL;
            ici3.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
            ici3.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            vkCreateImage(dev, &ici3, nullptr, &dummy_3d_img);
            vkGetImageMemoryRequirements(dev, dummy_3d_img, &req);
            mai.allocationSize = req.size;
            mai.memoryTypeIndex = vk.find_memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            vkAllocateMemory(dev, &mai, nullptr, &dummy_3d_mem);
            vkBindImageMemory(dev, dummy_3d_img, dummy_3d_mem, 0);
            ivci.image = dummy_3d_img;
            ivci.viewType = VK_IMAGE_VIEW_TYPE_3D;
            ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCreateImageView(dev, &ivci, nullptr, &dummy_3d_view);

            // Upload white pixels {255,255,255,255} to all 6 layers + 3D image and transition to SHADER_READ_ONLY_OPTIMAL
            const u32 whites[6] = {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu};
            std::memcpy(ring_mapped + 65536u, whites, sizeof(whites));
            VkCommandBuffer cmd = vk.begin_immediate();
            transition_raw(cmd, dummy_img, VK_IMAGE_ASPECT_COLOR_BIT, 1, 6,
                           VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            VkBufferImageCopy bic{};
            bic.bufferOffset = 65536u;
            bic.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 6};
            bic.imageExtent = {1, 1, 1};
            vkCmdCopyBufferToImage(cmd, ring_buf, dummy_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bic);
            transition_raw(cmd, dummy_img, VK_IMAGE_ASPECT_COLOR_BIT, 1, 6,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

            transition_raw(cmd, dummy_3d_img, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1,
                           VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            bic.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            vkCmdCopyBufferToImage(cmd, ring_buf, dummy_3d_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bic);
            transition_raw(cmd, dummy_3d_img, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            vk.end_immediate(cmd);

            auto sci = vk_init<VkSamplerCreateInfo>(VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO);
            sci.magFilter = VK_FILTER_LINEAR;
            sci.minFilter = VK_FILTER_LINEAR;
            sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
            sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            sci.maxLod = 16.0f;
            vkCreateSampler(dev, &sci, nullptr, &dummy_sampler);

            std::vector<VkDescriptorImageInfo> img2d_infos(kMaxBindlessTextures);
            std::vector<VkDescriptorImageInfo> cube_infos(kMaxBindlessTextures);
            std::vector<VkDescriptorImageInfo> arr2d_infos(kMaxBindlessTextures);
            std::vector<VkDescriptorImageInfo> img3d_infos(kMaxBindlessTextures);
            for (u32 i = 0; i < kMaxBindlessTextures; ++i) {
                img2d_infos[i] = {VK_NULL_HANDLE, dummy_img_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
                cube_infos[i] = {VK_NULL_HANDLE, dummy_cube_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
                arr2d_infos[i] = {VK_NULL_HANDLE, dummy_2darr_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
                img3d_infos[i] = {VK_NULL_HANDLE, dummy_3d_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
                bound_tex_views[i] = dummy_img_view;
                bound_tex_binding[i] = 0;
            }
            std::vector<VkDescriptorImageInfo> smp_infos(kMaxBindlessSamplers);
            for (u32 i = 0; i < kMaxBindlessSamplers; ++i) {
                smp_infos[i] = {dummy_sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
                bound_smp_slots[i] = dummy_sampler;
            }
            VkWriteDescriptorSet writes[5]{};
            const u32 img_bindings[4] = {0, 2, 3, 4};
            const VkDescriptorImageInfo* img_ptrs[4] = {img2d_infos.data(), cube_infos.data(), arr2d_infos.data(), img3d_infos.data()};
            for (u32 k = 0; k < 4; ++k) {
                writes[k].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                writes[k].dstSet = bindless_set;
                writes[k].dstBinding = img_bindings[k];
                writes[k].descriptorCount = kMaxBindlessTextures;
                writes[k].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
                writes[k].pImageInfo = img_ptrs[k];
            }
            writes[4].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[4].dstSet = bindless_set;
            writes[4].dstBinding = 1;
            writes[4].descriptorCount = kMaxBindlessSamplers;
            writes[4].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
            writes[4].pImageInfo = smp_infos.data();
            vkUpdateDescriptorSets(dev, 5, writes, 0, nullptr);
        }

        // 8. Frame command buffers, readback staging buffers & synchronization objects
        {
            auto cbai = vk_init<VkCommandBufferAllocateInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
            cbai.commandPool = vk.command_pool();
            cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            cbai.commandBufferCount = 1;

            auto fci = vk_init<VkFenceCreateInfo>(VK_STRUCTURE_TYPE_FENCE_CREATE_INFO);
            fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
            auto sci = vk_init<VkSemaphoreCreateInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO);

            for (u32 s = 0; s < slots_made; ++s) {
                vkAllocateCommandBuffers(dev, &cbai, &frame_slots[s].cmd);
                vkAllocateCommandBuffers(dev, &cbai, &frame_slots[s].present_cmd);
                vkAllocateCommandBuffers(dev, &cbai, &frame_slots[s].spare_cmd);
                vkAllocateCommandBuffers(dev, &cbai, &frame_slots[s].after_cmd);
                vkAllocateCommandBuffers(dev, &cbai, &frame_slots[s].before_cmd);
                vkAllocateCommandBuffers(dev, &cbai, &frame_slots[s].between_cmd);
                vkCreateFence(dev, &fci, nullptr, &frame_slots[s].cmd_fence);
                vkCreateFence(dev, &fci, nullptr, &frame_slots[s].results_fence);
                vkCreateFence(dev, &fci, nullptr, &frame_slots[s].present_fence);
                vkCreateFence(dev, &fci, nullptr, &frame_slots[s].spare_fence);
                vkCreateSemaphore(dev, &sci, nullptr, &frame_slots[s].img_avail_sem);
                frame_slots[s].ring_base = (s == 0u) ? 65536ULL : s * kRingSliceSize;
                frame_slots[s].ring_end = (s + 1u) * kRingSliceSize;

                // Per-slot host-cached readback buffer for zero-stall GPU->CPU Downsample/CopyT2T readbacks!
                auto rbci = vk_init<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
                rbci.size = kReadbackBufSize + kMaxOcclusionQueries * sizeof(u64);  // The counts come last, see copy_sample_counts
                rbci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
                rbci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
                vkCreateBuffer(dev, &rbci, nullptr, &frame_slots[s].readback_buf);
                VkMemoryRequirements rbreq{};
                vkGetBufferMemoryRequirements(dev, frame_slots[s].readback_buf, &rbreq);
                auto rbmai = vk_init<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
                rbmai.allocationSize = rbreq.size;
                u32 mt = vk.find_memory_type(
                    rbreq.memoryTypeBits,
                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
                if (mt == UINT32_MAX) {
                    mt = vk.find_memory_type(
                        rbreq.memoryTypeBits,
                        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
                }
                rbmai.memoryTypeIndex = mt;
                need(vkAllocateMemory(dev, &rbmai, nullptr, &frame_slots[s].readback_mem), "memory for the results");
                vkBindBufferMemory(dev, frame_slots[s].readback_buf, frame_slots[s].readback_mem, 0);
                need(vkMapMemory(dev, frame_slots[s].readback_mem, 0, VK_WHOLE_SIZE, 0,
                                 reinterpret_cast<void**>(&frame_slots[s].readback_mapped)), "memory for the results");

                auto qpci = vk_init<VkQueryPoolCreateInfo>(VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO);
                qpci.queryType = VK_QUERY_TYPE_OCCLUSION;
                qpci.queryCount = kMaxOcclusionQueries;
                vkCreateQueryPool(dev, &qpci, nullptr, &frame_slots[s].query_pool);
            }
            cur_slot = 0u;

            const std::size_t sc_cnt = std::max<std::size_t>(1, vk.swapchain_images().size());
            render_done_sems.resize(sc_cnt, VK_NULL_HANDLE);
            for (std::size_t i = 0; i < sc_cnt; ++i) {
                vkCreateSemaphore(dev, &sci, nullptr, &render_done_sems[i]);
            }
        }

        // Half of the CPU, so that the game keeps running well while its shaders compile.
        if (vk.has_pipeline_library()) {
            shader_parts.start(vk.device(), pipeline_layout, std::max(1u, std::thread::hardware_concurrency() / 2));
        }

        std::tie(hdr, scene_light) = wanted_light();
        if (hdr && !light_output.start(vk)) start_failed("The graphics card \"" + vk.device_name() + "\" could not start HDR.\n\nTurn it off in the options.");
        start_upscaler(why_not_upscaled[static_cast<usize>(cfg.upscaler)]);
        make_presenter();
        if (cfg.frame_rate != kGameFrameRate) say_frame_rate();

        if (cfg.sharper_textures) std::fprintf(stderr, "[b2_gfx] Texture quality: enhanced\n");
        if (cfg.clean_shadows) std::fprintf(stderr, "[b2_gfx] Shadow patches: fixed\n");
        if (cfg.ambient_occlusion != platform::AmbientOcclusion::Off) start_ambient_occlusion();
        rt::g_game_options.follow_buttons = has_menu;
        start_hud_quality();
        if (cfg.gpu_texture_decoding) start_texture_decoder();

        initialized = true;
        if (cfg.settings && vk.window()) {
            menu = std::make_unique<menu::GameMenu>(*cfg.settings, std::move(running), menu::Story{rt::story_places, rt::current_place, cfg.copy_save});
            followed = cfg.settings->values();
            if (menu_output.start(vk)) vk.set_event_taker([this](const SDL_Event& e) { return menu->take(e, vk.window()); });
        }
    }

    void say_frame_rate() const {
        const u32 rate = nvn_config().frame_rate;
        std::fprintf(stderr, "[b2_gfx] Frame rate: %s\n", rate != kGameFrameRate && !presenter ? "60, no memory for more" : rate == 0 ? "no limit" : std::to_string(rate).c_str());
    }

    void start_texture_decoder() {
        const bool ready = texture_decoder.ready() || texture_decoder.start(vk, ring_buf, kRingSliceSize);
        std::fprintf(stderr, "[b2_gfx] Texture decoding: %s\n", ready ? "graphics card" : "CPU, because the graphics card could not");
    }

    // What the options have for `hdr` and `scene_light`
    std::pair<bool, bool> wanted_light() const {
        const bool on = nvn_config().hdr != platform::Hdr::Off;
        return {on, on && nvn_config().hdr_highlights};
    }
    // The graphics card must be idle. The pictures of the game follow in resize_pictures.
    void change_light() {
        std::tie(hdr, scene_light) = wanted_light();
        if (hdr && !light_output.ready() && !light_output.start(vk)) hdr = scene_light = false;
        if (!hdr) std::fprintf(stderr, "[b2_gfx] HDR: off%s\n", wanted_light().first ? ", because this graphics card could not start it" : "");
    }

    void start_ambient_occlusion() {
        const platform::AmbientOcclusion method = nvn_config().ambient_occlusion;
        const bool started = ambient_occlusion.start(vk, image_memory, method, {scene_scale.width, scene_scale.height}, ring_buf);
        if (started) write_picture_slot(kShadePlace, ambient_occlusion.result());
        std::fprintf(stderr, "[b2_gfx] Ambient occlusion: %s\n", !started ? "off, because this graphics card cannot make it"
                                                                          : method == platform::AmbientOcclusion::GtVbao ? "GTVBAO" : "XeGTAO");
    }

    // What the vertex shaders write for it, see kPlaceBefore, and twice the values for each one
    static bool limits_for_upscaler(const VkPhysicalDeviceLimits& limits) {
        return limits.maxVertexOutputComponents >= 128 && limits.maxFragmentInputComponents >= 128 && limits.maxBoundDescriptorSets >= 4 &&
               limits.maxPerStageDescriptorUniformBuffers >= 2 * kUniformBuffersPerStage + 1;
    }

    // When the pictures start or stop needing it. The graphics card must be idle.
    void make_presenter() {
        const auto& cfg = nvn_config();
        for (FrameSlot* fs : slots_oldest_first()) drain_slot_readbacks(*fs);  // The results are in another place without it
        if (presenter) vk.mark_swapchain_stale();  // It can have one of its images
        presenter.reset();
        if (cfg.frame_rate != kGameFrameRate || upscaler) {
            presenter = std::make_unique<PicturePresenter>(vk, ring_buf, cfg.frame_rate, cfg.headless, hdr ? &light_output : nullptr, upscaler ? &scene_upscaler : nullptr);
            if (!presenter->ready()) presenter.reset();
            if (!presenter && upscaler) stop_upscaler("there is no memory for it");
        }
        frames_in_flight = presenter ? slots_made : 2u;
        cur_slot %= frames_in_flight;
        prof_shown_prev = prof_early_prev = 0;
        vk.set_every_picture(presenter != nullptr);
    }

    // The one that the options have now. The graphics card must be idle.
    void change_upscaler() {
        const auto& cfg = nvn_config();
        scene_upscaler.stop();
        upscaler = nullptr;
        if (cfg.upscaler == platform::Upscaler::Off) {
            std::fprintf(stderr, "[b2_gfx] Upscaler: off\n");
            return;
        }
        std::string why;
        auto& library = library_of(cfg.upscaler).loaded;
        if (!library) library = Upscaler::load(cfg.upscaler, cfg.upscaler_folder, why);
        upscaler = library.get();
        if (!upscaler) stop_upscaler(why);
    }

    void start_upscaler(std::string why_not) {
        if (nvn_config().upscaler == platform::Upscaler::Off) return;
        const VkExtent2D scene{scene_scale.width, scene_scale.height}, result{screen_scale.width, screen_scale.height};
        if (upscaler && !scene_upscaler.start(vk, image_memory, *upscaler, {scene, result, nvn_config().upscaler_quality, nvn_config().dlss_model, scene_light}, ring_buf, why_not)) upscaler = nullptr;
        if (!upscaler) {
            stop_upscaler(why_not);
            return;
        }
        write_picture_slot(kUpscaledPlace, scene_upscaler.result());
        const VkDescriptorBufferInfo shift{scene_upscaler.shift(), 0, SceneUpscaler::kShiftSize};
        auto w = vk_init<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
        w.dstSet = bindless_set;
        w.dstBinding = kShiftBinding;
        w.descriptorCount = 1;
        w.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        w.pBufferInfo = &shift;
        vkUpdateDescriptorSets(vk.device(), 1, &w, 0, nullptr);
        std::fprintf(stderr, "[b2_gfx] Upscaler: %s, 3D scene at %ux%u\n", upscaler->name().c_str(), scene.width, scene.height);
    }
    void stop_upscaler(const std::string& why) {
        scene_upscaler.stop();
        upscaler = nullptr;
        scene_scale = screen_scale;
        std::fprintf(stderr, "[b2_gfx] Upscaler: off, because %s\n", why.c_str());
    }

    void shutdown() {

        std::lock_guard<std::mutex> lk(mtx);
        shutdown_unlocked();
    }

    void shutdown_unlocked() {
        if (!initialized) return;
        VkDevice dev = vk.device();
        close_pictures();
        presenter.reset();
        vk.wait_idle();
        scene_upscaler.stop();
        upscaler = nullptr;
        upscalers = {};
        larger_pictures.stop();
        button_pictures.stop();
        texture_decoder.stop();
        ambient_occlusion.stop();
        light_output.stop();
        menu_output.stop();
        kept_pictures.clear();

        for (auto& [_, p] : pipeline_cache) vkDestroyPipeline(dev, p, nullptr);
        pipeline_cache.clear();
        for (VkPipeline p : interface_parts) vkDestroyPipeline(dev, p, nullptr);
        interface_parts.clear();
        shader_parts.stop();
        for (auto& [_, m] : shader_mod_cache) vkDestroyShaderModule(dev, m, nullptr);
        shader_mod_cache.clear();
        shader_mod_hashes.clear();
        for (auto& [_, t] : textures) destroy_texture_vk(t);
        textures.clear();
        backing_cache.clear();
        half_pictures.clear();
        for (CutPicture& cut : cut_pictures) {
            if (cut.view != VK_NULL_HANDLE) vkDestroyImageView(dev, cut.view, nullptr);
            cut = {};
        }
        for (LightPlace& place : light_places) {
            if (place.view != VK_NULL_HANDLE) vkDestroyImageView(dev, place.view, nullptr);
            place = {};
        }
        for (NvnTexture* picture : {&light_picture, &held_picture}) {
            if (picture->attach_view != VK_NULL_HANDLE) vkDestroyImageView(dev, picture->attach_view, nullptr);
            *picture = {};
        }
        image_memory.shutdown(dev);
        pool_textures.clear();
        dirty_tex_queue.clear();
        for (auto& [_, s] : samplers) {
            if (s.sampler != VK_NULL_HANDLE) vkDestroySampler(dev, s.sampler, nullptr);
            if (s.sharp != VK_NULL_HANDLE) vkDestroySampler(dev, s.sharp, nullptr);
        }
        samplers.clear();
        for (auto& [_, s] : smooth_samplers) vkDestroySampler(dev, s, nullptr);
        smooth_samplers.clear();
        for (auto& [_, p] : pools) {
            if (p.vk_buf != VK_NULL_HANDLE) vkDestroyBuffer(dev, p.vk_buf, nullptr);
            if (p.vk_mem != VK_NULL_HANDLE) vkFreeMemory(dev, p.vk_mem, nullptr);
        }
        pools.clear();

        for (auto& fs : frame_slots) {
            if (fs.img_avail_sem) vkDestroySemaphore(dev, fs.img_avail_sem, nullptr);
            if (fs.cmd_fence) vkDestroyFence(dev, fs.cmd_fence, nullptr);
            if (fs.results_fence) vkDestroyFence(dev, fs.results_fence, nullptr);
            if (fs.present_fence) vkDestroyFence(dev, fs.present_fence, nullptr);
            if (fs.spare_fence) vkDestroyFence(dev, fs.spare_fence, nullptr);
            if (fs.ubo_pool) vkDestroyDescriptorPool(dev, fs.ubo_pool, nullptr);
            if (fs.query_pool) vkDestroyQueryPool(dev, fs.query_pool, nullptr);
            if (fs.readback_buf) vkDestroyBuffer(dev, fs.readback_buf, nullptr);
            if (fs.readback_mem) vkFreeMemory(dev, fs.readback_mem, nullptr);
            fs = FrameSlot{};
        }
        for (VkSemaphore s : render_done_sems) {
            if (s) vkDestroySemaphore(dev, s, nullptr);
        }
        render_done_sems.clear();
        if (dummy_sampler) vkDestroySampler(dev, dummy_sampler, nullptr);
        if (dummy_3d_view) vkDestroyImageView(dev, dummy_3d_view, nullptr);
        if (dummy_3d_img) vkDestroyImage(dev, dummy_3d_img, nullptr);
        if (dummy_3d_mem) vkFreeMemory(dev, dummy_3d_mem, nullptr);
        if (dummy_2darr_view) vkDestroyImageView(dev, dummy_2darr_view, nullptr);
        if (dummy_cube_view) vkDestroyImageView(dev, dummy_cube_view, nullptr);
        if (dummy_img_view) vkDestroyImageView(dev, dummy_img_view, nullptr);
        if (dummy_img) vkDestroyImage(dev, dummy_img, nullptr);
        if (dummy_img_mem) vkFreeMemory(dev, dummy_img_mem, nullptr);
        if (ring_buf) vkDestroyBuffer(dev, ring_buf, nullptr);
        if (ring_mem) vkFreeMemory(dev, ring_mem, nullptr);
        if (bindless_pool) vkDestroyDescriptorPool(dev, bindless_pool, nullptr);
        if (pipeline_layout) vkDestroyPipelineLayout(dev, pipeline_layout, nullptr);
        if (bindless_set_layout) vkDestroyDescriptorSetLayout(dev, bindless_set_layout, nullptr);
        for (VkDescriptorSetLayout l : ubo_set_layouts) vkDestroyDescriptorSetLayout(dev, l, nullptr);

        vk.shutdown();
        initialized = false;
    }

    // -------------------------------------------------------------------------
    // Helpers
    // -------------------------------------------------------------------------
    static VkImageAspectFlags tex_aspect(const NvnTexture& t) {
        if (t.is_depth && t.is_stencil) return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
        if (t.is_depth) return VK_IMAGE_ASPECT_DEPTH_BIT;
        if (t.is_stencil) return VK_IMAGE_ASPECT_STENCIL_BIT;
        return VK_IMAGE_ASPECT_COLOR_BIT;
    }

    void transition_tex(VkCommandBuffer cmd, NvnTexture& t, VkImageLayout new_l, bool force_barrier = false) {
        if (const auto b = barrier_of(t, new_l, force_barrier)) image_barriers(cmd, {&*b, 1});
    }

    // To draw a submission once more, the pictures that it reads before it writes them again have to be as they were. `whole`: what is
    // about to be written covers all of it, as a clear does, so what it had does not matter.
    void note_use(VkImageBacking& picture, VkImageLayout layout, bool whole) {
        VkImageBacking::Use& use = picture.uses[noted_submissions % 2];
        if (use.submission != noted_submissions) use = {noted_submissions, !(whole && layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL), false};
        use.writes |= layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL && layout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    }

    // For the caller to write down. Nothing if none is needed.
    std::optional<VkImageMemoryBarrier2> barrier_of(NvnTexture& t, VkImageLayout new_l, bool force_barrier = false) {
        if (!t.backing || t.backing->image == VK_NULL_HANDLE) return std::nullopt;
        const VkImageLayout old_l = t.backing->layout;
        if (notes_uses) note_use(*t.backing, new_l, force_barrier && t.levels * t.array_layers == 1);
        if (old_l == new_l && !force_barrier) return std::nullopt;
        if (presenter && t.backing->used_in != picture_serial) {
            t.backing->used_in = picture_serial;
            layouts_before.push_back({t.backing.get(), {t.backing->image, tex_aspect(t), t.levels, t.array_layers, old_l, old_l}});
        }
        t.backing->layout = new_l;
        if (new_l != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL && new_l != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL) {
            t.backing->cut_is_current = false;
            ++t.backing->changes;
        }
        return image_barrier(t.backing->image, tex_aspect(t), t.levels, t.array_layers, old_l, new_l);
    }

    // The last pictures stay open to be drawn again until the next ones are there. This draws them for the last time. Needed
    // before anything they use is changed or destroyed, and before other work that has to come after them.
    void close_pictures() {
        if (!presenter) return;
        presenter->finish();
        if (handed_over.draws == VK_NULL_HANDLE) return;
        submit_open(handed_over);
        vk.submit(0, nullptr, handed_over.drawn_once);
        handed_over = {};
    }

    // Draws a picture that `presenter` did not get, as it is. That one must have finished the others.
    void submit_open(const GamePicture& p) {
        const FrameSlot& slot = frame_slots[cur_slot];
        std::array<VkCommandBuffer, 4> buffers;
        auto si = vk_init<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
        si.pCommandBuffers = buffers.data();
        const auto add = [&](VkCommandBuffer cmd, const auto& write) {
            auto bi = vk_init<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
            bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            vkResetCommandBuffer(cmd, 0);
            vkBeginCommandBuffer(cmd, &bi);
            write(cmd);
            vkEndCommandBuffer(cmd);
            buffers[si.commandBufferCount++] = cmd;
        };
        if (upscaler) add(slot.before_cmd, [&](VkCommandBuffer cmd) { scene_upscaler.begin(cmd, p.scene.has_value()); });
        buffers[si.commandBufferCount++] = p.draws;
        if (p.scene) add(slot.between_cmd, [&](VkCommandBuffer cmd) { scene_upscaler.draw(cmd, SceneUpscaler::kCommandBuffers - 1 - cur_slot, *p.scene, true, 1000.0f / kGameFrameRate); });
        if (p.draws_after != VK_NULL_HANDLE) buffers[si.commandBufferCount++] = p.draws_after;
        if (const VkResult r = vk.submit(1, &si, p.done); r != VK_SUCCESS) {
            std::fprintf(stderr, "[b2_gfx] ERROR: vkQueueSubmit (early) failed: %d\n", static_cast<int>(r));
        }
    }

    void wait_idle() {
        close_pictures();
        vk.wait_idle();
    }

    VkResult wait_for_fence(VkFence fence, u64 timeout_ns = UINT64_MAX) {
        if (presenter) presenter->wait_until_given(fence);
        return vkWaitForFences(vk.device(), 1, &fence, VK_TRUE, timeout_ns);
    }

    bool is_finished(const FrameSlot& slot) {
        return !(presenter && presenter->holds(slot.cmd_fence)) && vkGetFenceStatus(vk.device(), slot.cmd_fence) == VK_SUCCESS;
    }

    VkResult wait_for(const FrameSlot& slot, u64 timeout_ns) {
        if (slot.submit_serial + 2 > given_serial) close_pictures();  // Only the last two can be open
        return wait_for_fence(slot.cmd_fence, timeout_ns);
    }

    // For what the game reads from a picture, which can then still be drawn again
    void wait_for_results(const FrameSlot& slot) {
        if (handed_over.done == slot.cmd_fence) close_pictures();
        wait_for_fence(presenter ? slot.results_fence : slot.cmd_fence);
    }

    // Sum occlusion query results. Only valid after the submission that recorded them has completed.
    u64 sum_sample_queries(const FrameSlot& slot, u32 first, u32 count) {
        u64 total = 0;
        for (u32 q = first; q < first + count; ++q) {
            u64 samples = 0;
            if (presenter) {
                std::memcpy(&samples, slot.readback_mapped + kReadbackBufSize + q * sizeof(u64), sizeof(samples));
                total += slot.query_scales[q].game_samples(samples);
            } else if (vkGetQueryPoolResults(vk.device(), slot.query_pool, q, 1, sizeof(samples), &samples, sizeof(samples),
                                      VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
                total += slot.query_scales[q].game_samples(samples);
            }
        }
        return total;
    }

    static void warn_unsupported_counter(u32 type) {
        static bool warned = false;
        if (warned) return;
        warned = true;
        std::fprintf(stderr, "[b2_gfx] WARNING: unsupported NVN counter use (type=%u; only samples-passed after a reset "
                             "in the same submission is emulated)\n", type);
    }

    // Write finished GPU->CPU results (counters and linear texture copies) to guest memory.
    void drain_slot_readbacks(FrameSlot& slot) {
        for (const auto& pc : slot.pending_counters) {
            // Only the value is written; the timestamp at +8 is not emulated.
            const u64 value = pc.base + sum_sample_queries(slot, pc.first_query, pc.num_queries);
            std::memcpy(g_mem_base + pc.dst_cpu_va, &value, sizeof(value));
        }
        slot.pending_counters.clear();
        if (slot.pending_readbacks.empty() || !slot.readback_mapped) return;
        for (const auto& rb : slot.pending_readbacks) {
            if (rb.dst_cpu_va < 0x10000ULL || rb.width == 0 || rb.height == 0) continue;
            const u64 row_bytes = static_cast<u64>(rb.width) * rb.bpp;
            const u64 dst_stride = (rb.dst_stride >= row_bytes) ? rb.dst_stride : row_bytes;
            const u64 total_dst = dst_stride * rb.height;
            if (rb.dst_cpu_va + total_dst > g_mem_size) continue;
            const u8* src = slot.readback_mapped + rb.src_buf_off;
            u8* dst = g_mem_base + rb.dst_cpu_va;
            if (dst_stride == row_bytes) {
                std::memcpy(dst, src, static_cast<std::size_t>(row_bytes * rb.height));
            } else {
                for (u32 y = 0; y < rb.height; ++y) {
                    std::memcpy(dst + static_cast<u64>(y) * dst_stride,
                                src + static_cast<u64>(y) * row_bytes,
                                static_cast<std::size_t>(row_bytes));
                }
            }
        }
        slot.pending_readbacks.clear();
        slot.readback_cursor = 0;
    }

    // A fence does not make GPU writes visible to the CPU by itself: call this after copying to a buffer that the CPU reads.
    static void make_copies_host_visible(VkCommandBuffer cmd) {
        auto mb = vk_init<VkMemoryBarrier2>(VK_STRUCTURE_TYPE_MEMORY_BARRIER_2);
        mb.srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
        mb.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        mb.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
        mb.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
        auto dep = vk_init<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
        dep.memoryBarrierCount = 1;
        dep.pMemoryBarriers = &mb;
        vkCmdPipelineBarrier2(cmd, &dep);
    }

    // Two frames may write the same address: deliver their results oldest first, so that the newest one stays.
    std::array<FrameSlot*, kMaxFramesInFlight> slots_oldest_first() {
        std::array<FrameSlot*, kMaxFramesInFlight> slots{};
        for (u32 i = 0; i < kMaxFramesInFlight; ++i) slots[i] = &frame_slots[i];
        std::sort(slots.begin(), slots.end(), [](const FrameSlot* a, const FrameSlot* b) { return a->submit_serial < b->submit_serial; });
        return slots;
    }

    VkImageView dummy_view_for_binding(u32 binding) const {
        switch (binding) {
            case 2: return dummy_cube_view;
            case 3: return dummy_2darr_view;
            case 4: return dummy_3d_view;
            default: return dummy_img_view;
        }
    }

    static u32 binding_for_view_type(VkImageViewType vt) {
        switch (vt) {
            case VK_IMAGE_VIEW_TYPE_CUBE:
            case VK_IMAGE_VIEW_TYPE_CUBE_ARRAY:
                return 2u;
            case VK_IMAGE_VIEW_TYPE_2D_ARRAY:
                return 3u;
            case VK_IMAGE_VIEW_TYPE_3D:
                return 4u;
            default:
                return 0u;
        }
    }

    u64 ring_alloc(u64 size, u64 align = 256ULL) {
        const u64 aligned = (ring_cursor + align - 1ULL) & ~(align - 1ULL);
        if (aligned + size > ring_slice_end) {
            std::fprintf(stderr, "[b2_gfx] WARNING: ring_alloc overflow (cursor=%llu, size=%llu > %llu)\n",
                         static_cast<unsigned long long>(aligned), static_cast<unsigned long long>(size),
                         static_cast<unsigned long long>(ring_slice_end));
            ring_cursor = ring_slice_base + std::min(size, ring_slice_end - ring_slice_base);
            return ring_slice_base;
        }
        ring_cursor = aligned + size;
        return aligned;
    }

    // Resolve a guest GPU address back to host CPU pointer + available bytes
    bool resolve_gpu_addr(u64 gpu_addr, const u8*& host_ptr, u64& avail_size, NvnMemPool** out_pool = nullptr, u64* out_off = nullptr) {
        if (gpu_addr == 0) return false;
        auto it = gpu_range_to_pool.upper_bound(gpu_addr);
        if (it != gpu_range_to_pool.begin()) {
            --it;
            auto pit = pools.find(it->second);
            if (pit != pools.end()) {
                NvnMemPool& p = pit->second;
                if (gpu_addr >= p.gpu_va && gpu_addr < p.gpu_va + p.size) {
                    const u64 off = gpu_addr - p.gpu_va;
                    if (out_pool) *out_pool = &p;
                    if (out_off) *out_off = off;
                    if (p.cpu_va != 0) {
                        host_ptr = g_mem_base + p.cpu_va + off;
                        avail_size = p.size - off;
                        return true;
                    }
                }
            }
        }
        // Fallback: if gpu_addr itself is a valid guest CPU VA inside arena
        if (gpu_addr >= 0x10000ULL && gpu_addr < g_mem_size) {
            host_ptr = g_mem_base + gpu_addr;
            avail_size = g_mem_size - gpu_addr;
            return true;
        }
        return false;
    }

    // Buffer over the pool's guest memory for large vertex / index data, or null if the driver cannot import it.
    // Pools are CPU_UNCACHED (0x2) in this game: NVN then makes CPU writes visible to the GPU without any
    // FlushMappedRange call, so a private copy of the pool would go stale as soon as a model is streamed in.
    VkBuffer imported_pool_buffer(NvnMemPool& p) {
        if (!p.import_tried && p.cpu_va != 0) {
            p.import_tried = true;
            if (!vk.import_host_buffer(g_mem_base + p.cpu_va, p.size, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
                                       p.vk_buf, p.vk_mem)) {
                std::fprintf(stderr, "[b2_gfx] Pool 0x%llx (%llu KiB): host memory import unavailable, copying vertex data per submit\n",
                             static_cast<unsigned long long>(p.pool_va), static_cast<unsigned long long>(p.size >> 10));
            }
        }
        return p.vk_buf;
    }

    // The graphics card must be idle
    void destroy_texture_vk(NvnTexture& t) {
        VkDevice dev = vk.device();
        if (t.decode_on_card) texture_decoder.forget_images();
        larger_pictures.forget(t.tex_va);
        button_pictures.forget(t.tex_va);
        rt::forget_button_picture(t.tex_va);
        for (u32 i = 0; i < kMaxBindlessTextures; ++i) {
            if (bound_tex_slots[i] == &t) {
                const u32 old_b = bound_tex_binding[i];
                bound_tex_slots[i] = nullptr;
                bound_tex_views[i] = dummy_img_view;
                bound_tex_binding[i] = 0;
                if (bindless_set != VK_NULL_HANDLE) {
                    VkDescriptorImageInfo ii{VK_NULL_HANDLE, dummy_view_for_binding(old_b), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
                    auto w = vk_init<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
                    w.dstSet = bindless_set;
                    w.dstBinding = old_b;
                    w.dstArrayElement = i;
                    w.descriptorCount = 1;
                    w.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
                    w.pImageInfo = &ii;
                    vkUpdateDescriptorSets(dev, 1, &w, 0, nullptr);
                }
            }
        }
        destroy_views(t);
        t.image = VK_NULL_HANDLE;
        t.backing.reset();
    }

    void destroy_views(NvnTexture& t) {
        for (auto& [_, vp] : t.extra_views) {
            if (vp.first != VK_NULL_HANDLE) vkDestroyImageView(vk.device(), vp.first, nullptr);
        }
        t.extra_views.clear();
        if (t.sample_view && t.sample_view != t.attach_view) vkDestroyImageView(vk.device(), t.sample_view, nullptr);
        if (t.attach_view) vkDestroyImageView(vk.device(), t.attach_view, nullptr);
        t.attach_view = VK_NULL_HANDLE;
        t.sample_view = VK_NULL_HANDLE;
    }

    BlockLinearParams make_bl_params(const NvnTexBuilder& b) const {
        const auto fi = nvn_format_info(b.format);
        BlockLinearParams p{};
        p.width = std::max(1u, b.width);
        p.height = std::max(1u, b.height);
        p.depth = (b.target == 2) ? std::max(1u, b.depth) : 1u;  // 3D depth vs array layers
        p.layers = (b.target == 8) ? 6u : ((b.target == 4 || b.target == 9) ? std::max(1u, b.depth) : 1u);
        p.mip_levels = std::max(1u, b.levels);
        p.block_w = fi.block_w;
        p.block_h = fi.block_h;
        p.bytes_per_block = std::max(1u, fi.bytes_per_block);
        if (b.has_packaged) {
            p.gob_height_log2 = b.packaged_layout[0] & 0x7u;
            p.gob_depth_log2 = (b.packaged_layout[0] >> 3) & 0x7u;
        } else {
            // Standard Tegra X1 auto block-height heuristic
            const u32 bh = (p.height + p.block_h - 1u) / p.block_h;
            const u32 gobs = (bh + 7u) / 8u;
            u32 lg = 4;
            while (lg > 0 && (1u << (lg - 1u)) >= gobs) --lg;
            p.gob_height_log2 = lg;
            p.gob_depth_log2 = 0;
        }
        return p;
    }

    // The pictures of the whole screen that the game draws, which are the ones that follow the internal resolution. The
    // linear ones are read by the CPU, and the small ones for effects like blur depend on their size.
    bool is_screen_picture(const NvnTexture& t) const {
        if (t.width != kGameWidth || t.height != kGameHeight || t.target != 1 || t.levels != 1 || t.has_packaged) return false;
        if (is_linear_tex(t.flags, t.stride, t.has_packaged)) return false;
        if (t.is_depth || t.is_stencil) return true;
        return !vk_format_is_uint(t.vk_format) && !vk_format_is_sint(t.vk_format) &&
               vk.image_format_has(t.vk_format, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT);
    }

    // The ones that are shown, and not those of the 3D scene
    static bool is_window_picture(const NvnTexture& t) { return t.vk_format == VK_FORMAT_B8G8R8A8_UNORM || (t.more_light && !t.is_scene); }

    // When the 3D scene is smaller than the finished picture, the game still copies one to the pictures of the other, for effects
    // over all of it and behind menus. So a picture of the scene that gets something of the finished size has a second image with
    // that size, and `is_large_now` tells which one has what it was given last.
    bool has_two_sizes(const NvnTexture& t) const {
        return scene_scale != screen_scale && t.backing && t.backing->scale == scene_scale && t.width == kGameWidth && t.height == kGameHeight;
    }
    static NvnTexture& current(NvnTexture& t) { return t.backing && t.backing->is_large_now ? *t.backing->large : t; }
    NvnTexture* bound_texture(u64 handle) const {
        NvnTexture* const t = handle ? bound_tex_slots[handle_tex_slot(handle)] : nullptr;
        return t ? &current(*t) : nullptr;
    }

    bool large_version(NvnTexture& t) {
        if (t.backing->large) return true;
        auto place = std::ranges::find_if(large_places, [](const auto& p) { return p.expired(); });
        if (place == large_places.end()) return false;
        const std::shared_ptr<NvnTexture> large(new NvnTexture, [this](NvnTexture* gone) {
            destroy_views(*gone);
            delete gone;
        });
        large->width = t.width;
        large->height = t.height;
        large->nvn_format = t.nvn_format;
        large->flags = t.flags;
        create_texture_vk(*large, &screen_scale);
        if (large->sample_view == VK_NULL_HANDLE) return false;
        write_picture_slot(kFirstLargePlace + static_cast<u32>(place - large_places.begin()), large->sample_view);
        *place = large;
        t.backing->large = large;
        return true;
    }
    u32 place_of_large(const NvnTexture& large) const {
        for (u32 i = 0; i < kLargePlaces; ++i) {
            if (large_places[i].lock().get() == &large) return kFirstLargePlace + i;
        }
        return 0;
    }

    // Outside of a rendering. With `keep` it still has the same picture.
    void change_size(VkCommandBuffer cmd, NvnTexture& t, bool large, bool keep) {
        if (t.backing->is_large_now == large || (large && !large_version(t))) return;
        NvnTexture &from = current(t), &to = large ? *t.backing->large : t;
        t.backing->is_large_now = large;
        if (!keep || from.backing->layout == VK_IMAGE_LAYOUT_UNDEFINED) return;
        transition_tex(cmd, from, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        transition_tex(cmd, to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, true);
        VkImageBlit whole{};
        whole.srcSubresource = whole.dstSubresource = {tex_aspect(t), 0, 0, 1};
        const VkExtent2D size = scaled_rect(from.backing->scale, 0, 0, t.width, t.height).extent, new_size = scaled_rect(to.backing->scale, 0, 0, t.width, t.height).extent;
        whole.srcOffsets[1] = {static_cast<i32>(size.width), static_cast<i32>(size.height), 1};
        whole.dstOffsets[1] = {static_cast<i32>(new_size.width), static_cast<i32>(new_size.height), 1};
        const bool smooth = !t.is_depth && !t.is_stencil && t.vk_format != VK_FORMAT_R32_SFLOAT;
        vkCmdBlitImage(cmd, from.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &whole, smooth ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
        to.backing->is_gpu_written = true;
        to.backing->is_finished = from.backing->is_finished;
    }

    static bool is_shadow_map(const NvnTexture& t) {
        return t.is_depth && t.width == kShadowWidth && t.height == kShadowHeight && t.target == 1 && t.levels == 1 && !t.has_packaged &&
               !is_linear_tex(t.flags, t.stride, t.has_packaged);
    }

    // The size that the options give to a picture of the game
    PictureScale wanted_scale(const NvnTexture& t) const {
        if (is_screen_picture(t)) return is_window_picture(t) ? screen_scale : scene_scale;
        return is_shadow_map(t) ? shadow_scale : PictureScale{};
    }

    // What the options give it for `more_light` and `is_scene`
    std::pair<bool, bool> light_for(const NvnTexture& t) const {
        // Only the pictures of the window have the second format, and only the 3D scene, its copies and what menus show in 3D the first
        const bool scene = scene_light && t.plain_format == VK_FORMAT_R8G8B8A8_UNORM && !t.decode_astc;
        if (!(scene || (hdr && t.plain_format == VK_FORMAT_B8G8R8A8_UNORM)) || !is_screen_picture(t)) return {false, false};
        return {true, scene};
    }

    static VkRect2D scaled_rect(PictureScale s, i64 x, i64 y, i64 w, i64 h) {
        const i32 left = s.edge_x(x), top = s.edge_y(y);
        return {{left, top}, {static_cast<u32>(s.edge_x(x + w) - left), static_cast<u32>(s.edge_y(y + h) - top)}};
    }

    void create_texture_vk(NvnTexture& t, const PictureScale* wanted = nullptr) {
        VkDevice dev = vk.device();
        const auto fi = nvn_format_info(t.nvn_format);
        t.vk_format = fi.vk_format;
        t.is_depth = fi.is_depth;
        t.is_stencil = fi.is_stencil;
        t.unpack_rgba4 = false;
        t.decode_astc = false;
        t.decode_on_card = false;

        if (t.vk_format == VK_FORMAT_D24_UNORM_S8_UINT || t.vk_format == VK_FORMAT_X8_D24_UNORM_PACK32) {  // AMD has no 24-bit depth
            if (!vk.image_format_has(t.vk_format, VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)) {
                t.vk_format = t.is_stencil ? VK_FORMAT_D32_SFLOAT_S8_UINT : VK_FORMAT_D32_SFLOAT;
            }
        }
        if (t.vk_format == VK_FORMAT_R4G4B4A4_UNORM_PACK16 && !vk.image_format_has(t.vk_format, VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)) {
            t.vk_format = VK_FORMAT_R8G8B8A8_UNORM;
            t.unpack_rgba4 = true;
        }
        if (t.nvn_format >= 121u && t.nvn_format <= 148u) {  // ASTC. Few PC graphics cards read it, so none is asked to.
            t.vk_format = fi.is_srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
            t.decode_astc = true;
            t.decode_on_card = nvn_config().gpu_texture_decoding && texture_decoder.ready() && t.target != 2 && t.levels <= TextureDecoder::kMostLevels;  // Not the 3D ones
        }
        if (t.vk_format == VK_FORMAT_UNDEFINED) t.vk_format = VK_FORMAT_R8G8B8A8_UNORM;
        // Safety guard: never pass an unsupported VkFormat to vkCreateImage on desktop GPUs
        if (!t.is_depth && !t.is_stencil && !vk.image_format_has(t.vk_format, VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)) {
            std::fprintf(stderr, "[b2_gfx] WARNING: Unsupported VkFormat %d (NVN fmt=%u \"%s\"), falling back to RGBA8\n",
                         static_cast<int>(t.vk_format), t.nvn_format, fi.name);
            t.vk_format = fi.is_srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
        }

        t.plain_format = t.vk_format;
        std::tie(t.more_light, t.is_scene) = light_for(t);
        if (t.more_light) t.vk_format = LightOutput::kPicture;

        t.array_layers = 1;
        t.cube_compatible = false;
        t.mutable_format = false;
        VkImageType img_type = VK_IMAGE_TYPE_2D;
        VkImageCreateFlags create_flags = 0;
        u32 img_depth = 1;
        if (t.target == 2) {  // 3D
            img_type = VK_IMAGE_TYPE_3D;
            img_depth = std::max(1u, t.depth);
        } else if (t.target == 8) {  // CUBE
            create_flags = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
            t.cube_compatible = true;
            t.array_layers = 6;
        } else if (t.target == 4 || t.target == 9) {  // 2D_ARRAY / CUBE_ARRAY
            t.array_layers = std::max(1u, t.depth);
            if (t.target == 9 || (t.array_layers >= 6 && (t.array_layers % 6) == 0 && t.width == t.height)) {
                create_flags = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
                t.cube_compatible = true;
            }
        }
        // Note: NVN 1D textures (target == 0) are backed as height=1 2D images so bindless texture2D[] works cleanly!

        const bool is_compressed = (fi.block_w > 1 || fi.block_h > 1);
        if ((t.flags & 4u) != 0 && !is_compressed && !t.is_depth && !t.is_stencil) {
            create_flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
            t.mutable_format = true;
        }

        // Reuse existing VkImageBacking if another live non-packaged NVNtexture aliases this exact VRAM region & format!
        BackingKey bkey{t.pool_va, t.pool_offset, t.width, t.height, img_depth, t.levels, t.array_layers, t.target, t.vk_format, t.decode_on_card ? 2u : t.decode_astc ? 1u : 0u};
        if (t.pool_va != 0 && !t.has_packaged) {
            auto bit = backing_cache.find(bkey);
            if (bit != backing_cache.end()) {
                if (auto sp = bit->second.lock()) {
                    t.backing = std::move(sp);
                    t.image = t.backing->image;
                }
            }
        }

        if (!t.backing) {
            VkImageUsageFlags usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                      VK_IMAGE_USAGE_TRANSFER_DST_BIT;
            if (t.is_depth || t.is_stencil) {
                usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
            } else if (!is_compressed && vk.image_format_has(t.vk_format, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)) {
                usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
            }

            PictureScale scale = wanted ? *wanted : wanted_scale(t);
            auto ici = vk_init<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
            ici.flags = create_flags;
            ici.imageType = img_type;
            ici.format = t.vk_format;
            ici.mipLevels = std::max(1u, t.levels);
            ici.arrayLayers = t.array_layers;
            ici.samples = VK_SAMPLE_COUNT_1_BIT;
            ici.tiling = VK_IMAGE_TILING_OPTIMAL;
            ici.usage = usage;
            ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            auto formats = vk_init<VkImageFormatListCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO);
            if (t.decode_on_card) TextureDecoder::allow(ici, formats);

            // Only a block-linear texture from CPU memory is sure to be written whole before the game reads it.
            const bool filled_by_upload = t.dirty_cpu_upload && !t.more_light && !is_linear_tex(t.flags, t.stride, t.has_packaged) &&
                                          !t.is_depth && !t.is_stencil;
            VkImage img = VK_NULL_HANDLE;
            ImageMemory::Allocation mem{};
            for (;; scale = {}) {  // A picture too large for the memory is made again at the size of the game
                ici.extent = {static_cast<u32>(scale.edge_x(std::max(1u, t.width))), static_cast<u32>(scale.edge_y(std::max(1u, t.height))), img_depth};
                if (vkCreateImage(dev, &ici, nullptr, &img) == VK_SUCCESS) {
                    VkMemoryRequirements req{};
                    vkGetImageMemoryRequirements(dev, img, &req);
                    mem = image_memory.allocate(vk, req, filled_by_upload);
                    if (mem.memory != VK_NULL_HANDLE) break;
                    vkDestroyImage(dev, img, nullptr);
                }
                std::fprintf(stderr, "[b2_gfx] ERROR: could not reserve a %ux%u texture (fmt=%u)\n", ici.extent.width, ici.extent.height, t.nvn_format);
                if (scale == PictureScale{}) return;
            }
            vkBindImageMemory(dev, img, mem.memory, mem.offset);

            auto bk = std::make_shared<VkImageBacking>();
            bk->dev = dev;
            bk->image = img;
            bk->pool = &image_memory;
            bk->memory = mem;
            bk->format = t.vk_format;
            bk->layout = VK_IMAGE_LAYOUT_UNDEFINED;
            bk->scale = scale;
            t.backing = bk;
            t.image = img;
            if (t.pool_va != 0 && !t.has_packaged) {
                backing_cache[bkey] = bk;
            }
        }

        // Attachment view (all aspects)
        VkImageViewType def_vt = (t.target == 0) ? VK_IMAGE_VIEW_TYPE_2D : nvn_target_to_vk_view(t.target);
        if (def_vt == VK_IMAGE_VIEW_TYPE_2D_ARRAY && t.array_layers == 1) {
            def_vt = VK_IMAGE_VIEW_TYPE_2D;
        }
        t.sample_view_type = def_vt;
        {
            auto ivci = vk_init<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
            ivci.image = t.image;
            ivci.viewType = def_vt;
            ivci.format = t.vk_format;
            ivci.subresourceRange = {tex_aspect(t), 0, t.levels, 0, t.array_layers};
            create_view(t, ivci, t.attach_view);
        }

        // Sampled view (Vulkan requires ONLY DEPTH or ONLY STENCIL aspect when sampling depth/stencil!)
        if (t.is_depth && t.is_stencil) {
            auto ivci = vk_init<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
            ivci.image = t.image;
            ivci.viewType = def_vt;
            ivci.format = t.vk_format;
            ivci.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, t.levels, 0, t.array_layers};
            create_view(t, ivci, t.sample_view);
        } else {
            t.sample_view = t.attach_view;
        }
    }

    VkResult create_view(const NvnTexture& t, VkImageViewCreateInfo info, VkImageView& view) {
        auto usage = vk_init<VkImageViewUsageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO);
        usage.usage = VK_IMAGE_USAGE_SAMPLED_BIT;  // Only the decoder writes, with views of its own
        if (t.decode_on_card) info.pNext = &usage;
        return vkCreateImageView(vk.device(), &info, nullptr, &view);
    }

    VkImageView create_custom_view(NvnTexture& t, const PackedTextureView* view, bool for_sampling,
                                   VkImageViewType* out_view_type = nullptr) {
        if (!view || view->flags == 0) {
            if (out_view_type) *out_view_type = t.sample_view_type;
            return for_sampling ? t.sample_view : t.attach_view;
        }

        // Deterministic cache key so SetRenderTargets never leaks VkImageViews across frames!
        u64 key = for_sampling ? 1ULL : 0ULL;
        const auto mix = [&](u64 v) { key ^= v + 0x9E3779B97F4A7C15ULL + (key << 6) + (key >> 2); };
        mix(view->flags);
        mix((static_cast<u64>(view->min_level) << 32) | view->num_levels);
        mix((static_cast<u64>(view->min_layer) << 32) | view->num_layers);
        mix((static_cast<u64>(view->target) << 32) | view->ds_mode);
        mix((view->flags & 4u) ? view->format : t.nvn_format);
        mix(static_cast<u64>(view->swz[0]) | (static_cast<u64>(view->swz[1]) << 8) |
            (static_cast<u64>(view->swz[2]) << 16) | (static_cast<u64>(view->swz[3]) << 24));
        auto cit = t.extra_views.find(key);
        if (cit != t.extra_views.end()) {
            if (out_view_type) *out_view_type = cit->second.second;
            return cit->second.first;
        }

        auto ivci = vk_init<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
        ivci.image = t.image;
        const u32 eff_tgt = (view->flags & 8u) ? view->target : t.target;
        ivci.viewType = (eff_tgt == 0) ? VK_IMAGE_VIEW_TYPE_2D : nvn_target_to_vk_view(eff_tgt);
        if ((ivci.viewType == VK_IMAGE_VIEW_TYPE_CUBE || ivci.viewType == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY) &&
            !t.cube_compatible) {
            ivci.viewType = (t.array_layers > 1) ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
        }
        if (for_sampling && ivci.viewType == VK_IMAGE_VIEW_TYPE_2D_ARRAY && t.array_layers == 1) {
            ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        }
        ivci.format = t.vk_format;
        if ((view->flags & 4u) && t.mutable_format && !t.more_light && view->format != t.nvn_format) {
            const auto base_fi = nvn_format_info(t.nvn_format);
            const auto view_fi = nvn_format_info(view->format);
            if (view_fi.vk_format != VK_FORMAT_UNDEFINED && !view_fi.is_depth && !view_fi.is_stencil &&
                view_fi.block_w == 1 && view_fi.block_h == 1 && view_fi.bytes_per_block == base_fi.bytes_per_block) {
                ivci.format = view_fi.vk_format;
            }
        }
        if (view->flags & 16u) {
            ivci.components.r = nvn_swizzle_to_vk(view->swz[0]);
            ivci.components.g = nvn_swizzle_to_vk(view->swz[1]);
            ivci.components.b = nvn_swizzle_to_vk(view->swz[2]);
            ivci.components.a = nvn_swizzle_to_vk(view->swz[3]);
        }
        VkImageAspectFlags aspect = tex_aspect(t);
        if (for_sampling && t.is_depth && t.is_stencil) {
            aspect = (view->flags & 32u && view->ds_mode == 1u) ? VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT;
        }
        const u32 base_mip = (view->flags & 1u) ? std::min(view->min_level, t.levels - 1u) : 0u;
        const u32 mip_cnt = (view->flags & 1u && view->num_levels > 0)
                                ? std::min(view->num_levels, t.levels - base_mip)
                                : (t.levels - base_mip);
        const u32 base_layer = (view->flags & 2u) ? std::min(view->min_layer, t.array_layers - 1u) : 0u;
        const u32 layer_cnt = (view->flags & 2u && view->num_layers > 0)
                                  ? std::min(view->num_layers, t.array_layers - base_layer)
                                  : (t.array_layers - base_layer);
        ivci.subresourceRange = {aspect, base_mip, std::max(1u, mip_cnt), base_layer, std::max(1u, layer_cnt)};
        VkImageView iv = VK_NULL_HANDLE;
        if (create_view(t, ivci, iv) == VK_SUCCESS) {
            t.extra_views[key] = {iv, ivci.viewType};
            if (out_view_type) *out_view_type = ivci.viewType;
            return iv;
        }
        if (out_view_type) *out_view_type = t.sample_view_type;
        return for_sampling ? t.sample_view : t.attach_view;
    }

    // Deswizzle (or linear-copy) all mip levels & array layers of an NVNtexture from CPU pool to VkImage!
    TexelConversion texel_conversion(const NvnTexture& t) const {
        if (t.decode_astc) return t.decode_on_card ? TexelConversion::None : TexelConversion::AstcToRgba8;
        return t.unpack_rgba4 ? TexelConversion::Rgba4ToRgba8 : TexelConversion::None;
    }

    TextureBlockLinearLayout texture_layout(const NvnTexture& t) {
        NvnTexBuilder tb{};
        tb.width = t.width;
        tb.height = t.height;
        tb.depth = t.depth;
        tb.levels = t.levels;
        tb.target = t.target;
        tb.format = t.nvn_format;
        tb.has_packaged = t.has_packaged;
        std::memcpy(tb.packaged_layout, t.packaged_layout, 8);
        return compute_block_linear_layout(make_bl_params(tb));
    }

    // Ring space that upload_texture_from_cpu needs at most.
    u64 upload_size(const NvnTexture& t) {
        const u32 bytes_per_block = std::max(1u, nvn_format_info(t.nvn_format).bytes_per_block);
        if (is_linear_tex(t.flags, t.stride, t.has_packaged)) return static_cast<u64>(t.width) * bytes_per_block * t.height + 16u;
        u64 layer_size = 0;
        for (const auto& m : texture_layout(t).mips) layer_size += converted_size(m, bytes_per_block, texel_conversion(t)) + 16u;
        return layer_size * t.array_layers;
    }

    // Needed before the end of the command buffer and before anything uses the textures. All of them wait together, so that the
    // card can work on many at the same time.
    void decode_textures(VkCommandBuffer cmd) {
        if (blocks_to_decode.empty()) return;
        std::vector<VkImageMemoryBarrier2> barriers;
        const auto change = [&](VkImageLayout layout) {
            barriers.clear();
            for (const auto& [t, _] : blocks_to_decode) {
                if (const auto b = barrier_of(*t, layout, true)) barriers.push_back(*b);
            }
            image_barriers(cmd, barriers);
        };
        change(VK_IMAGE_LAYOUT_GENERAL);
        for (const auto& [t, blocks] : blocks_to_decode) {
            const auto fi = nvn_format_info(t->nvn_format);
            if (!texture_decoder.decode(cmd, {t->image, blocks, t->width, t->height, t->levels, t->array_layers, fi.block_w, fi.block_h})) {
                std::fprintf(stderr, "[b2_gfx] ERROR: no memory to decode a %ux%u texture\n", t->width, t->height);
            }
        }
        change(VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        blocks_to_decode.clear();
    }

    // Records the copy, and leaves the pixels to convert_texture_rows(pending_rows) before the submission. With the decoder of the
    // graphics card, decode_textures has to follow.
    void upload_texture_from_cpu(VkCommandBuffer cmd, NvnTexture& t) {
        // The CPU never fills the pictures that are drawn larger: their memory only changes because of its neighbours
        if (t.image == VK_NULL_HANDLE || t.cpu_va == 0 || t.is_depth || t.is_stencil || t.more_light || t.backing->scale != PictureScale{}) {
            t.dirty_cpu_upload = false;
            return;
        }
        const auto fi = nvn_format_info(t.nvn_format);
        const u8* src_base = g_mem_base + t.cpu_va;

        const bool is_linear = is_linear_tex(t.flags, t.stride, t.has_packaged);
        const bool on_card = !is_linear && t.decode_on_card;
        if (on_card && std::ranges::any_of(blocks_to_decode, [&](const auto& b) { return b.first->backing == t.backing; })) {
            t.dirty_cpu_upload = false;  // Another texture has the same image, for the same memory
            return;
        }
        if (!on_card) transition_tex(cmd, t, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, true);

        if (is_linear) {
            const u32 bpp = std::max(1u, fi.bytes_per_block);
            const u32 row_bytes = t.width * bpp;
            const u32 stride = (t.stride >= row_bytes) ? t.stride : row_bytes;
            const u64 upload_bytes = static_cast<u64>(row_bytes) * t.height;
            const u64 dst_off = ring_alloc(upload_bytes, 16ULL);
            for (u32 y = 0; y < t.height; ++y) {
                std::memcpy(ring_mapped + dst_off + static_cast<u64>(y) * row_bytes,
                            src_base + static_cast<u64>(y) * stride, row_bytes);
            }
            VkBufferImageCopy bic{};
            bic.bufferOffset = dst_off;
            bic.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            bic.imageExtent = {t.width, t.height, 1};
            vkCmdCopyBufferToImage(cmd, ring_buf, t.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bic);
            transition_tex(cmd, t, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            t.dirty_cpu_upload = false;
            return;
        }

        // Tegra X1 Block-Linear deswizzle for all mip levels & array layers!
        const auto layout = texture_layout(t);
        TextureRows rows{};
        rows.bytes_per_block = fi.bytes_per_block;
        rows.block_w = fi.block_w;
        rows.block_h = fi.block_h;
        rows.conversion = texel_conversion(t);
        if (can_be_larger(t)) larger_pictures.changed(t.tex_va, {src_base, static_cast<std::size_t>(t.storage_size)}, last_submit.serial + 1);
        for (u32 layer = 0; layer < t.array_layers; ++layer) {
            for (u32 mip = 0; mip < layout.mips.size(); ++mip) {
                rows.mip = layout.mips[mip];
                const auto& m = rows.mip;
                const u64 bytes = converted_size(m, fi.bytes_per_block, rows.conversion);
                if (bytes == 0) continue;
                const u64 dst_off = ring_alloc(bytes, 16ULL);
                rows.src = src_base + static_cast<u64>(layer) * layout.layer_stride + m.offset_in_layer;
                rows.dst = ring_mapped + dst_off;
                add_texture_rows(pending_rows, rows);
                if (on_card) {
                    if (layer == 0 && mip == 0) blocks_to_decode.push_back({&t, dst_off});  // The others follow it, without gaps
                    decoded_bytes += static_cast<u64>(m.mip_w) * m.mip_h * 4u;
                    continue;
                }
                VkBufferImageCopy bic{};
                bic.bufferOffset = dst_off;
                bic.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip, layer, 1};
                bic.imageExtent = {m.mip_w, m.mip_h, m.mip_d};
                vkCmdCopyBufferToImage(cmd, ring_buf, t.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bic);
            }
        }
        if (!on_card) transition_tex(cmd, t, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        t.dirty_cpu_upload = false;
    }

    static bool vk_format_is_uint(VkFormat f) {
        switch (f) {
            case VK_FORMAT_R8_UINT: case VK_FORMAT_R16_UINT: case VK_FORMAT_R32_UINT:
            case VK_FORMAT_R8G8_UINT: case VK_FORMAT_R16G16_UINT: case VK_FORMAT_R32G32_UINT:
            case VK_FORMAT_R8G8B8_UINT: case VK_FORMAT_R16G16B16_UINT: case VK_FORMAT_R32G32B32_UINT:
            case VK_FORMAT_R8G8B8A8_UINT: case VK_FORMAT_R16G16B16A16_UINT: case VK_FORMAT_R32G32B32A32_UINT:
            case VK_FORMAT_A2B10G10R10_UINT_PACK32:
                return true;
            default:
                return false;
        }
    }
    static bool vk_format_is_sint(VkFormat f) {
        switch (f) {
            case VK_FORMAT_R8_SINT: case VK_FORMAT_R16_SINT: case VK_FORMAT_R32_SINT:
            case VK_FORMAT_R8G8_SINT: case VK_FORMAT_R16G16_SINT: case VK_FORMAT_R32G32_SINT:
            case VK_FORMAT_R8G8B8_SINT: case VK_FORMAT_R16G16B16_SINT: case VK_FORMAT_R32G32B32_SINT:
            case VK_FORMAT_R8G8B8A8_SINT: case VK_FORMAT_R16G16B16A16_SINT: case VK_FORMAT_R32G32B32A32_SINT:
            case VK_FORMAT_A2B10G10R10_SINT_PACK32:
                return true;
            default:
                return false;
        }
    }

    bool translate_shader(const NvnProgramStage& st, CompiledShader& out, std::string& err, u32 uint_attr_mask,
                                 u32 sint_attr_mask, u32 fs_rt_mask, u32 extra_outputs, u32& code_sz, u32& sph_off,
                                 std::size_t& gpu_sz, bool motion = false) {
        std::memcpy(&code_sz, g_mem_base + st.ctrl_va + 0x6F8, 4);
        std::memcpy(&sph_off, g_mem_base + st.ctrl_va + 0x708, 4);
        gpu_sz = std::clamp<std::size_t>(sph_off + 0x50 + code_sz + 0x400, 0x400, 0x40000);
        return compile_maxwell_to_spirv(g_mem_base + st.ctrl_va, 0x1000, g_mem_base + st.gpu_data, gpu_sz,
                                        out, err, uint_attr_mask, sint_attr_mask, fs_rt_mask, extra_outputs, nvn_config().sharper_textures,
                                        nvn_config().clean_shadows, hdr, scene_light, ambient_occlusion.ready(), scene_upscaler.ready(), motion);
    }

    // Starts compiling a shader the game has just loaded. The SPIR-V depends a little on how it is drawn, so this takes
    // the usual case first and then the other one the game uses. A wrong guess only means compiling at the first draw.
    // `next_reads` are the inputs of the fragment shader that goes with a vertex shader. Returns the inputs of this one.
    u32 compile_ahead(const NvnProgramStage& st, u32 next_reads) {
        if (!initialized || !vk.has_pipeline_library() || st.stage == MaxwellStage::Unknown) return 0;
        const bool is_vs = (st.stage == MaxwellStage::Vertex);
        u32 extra_outputs = 0;
        auto enqueue = [&](u32 uint_attr_mask, u32 fs_rt_mask, bool likely, bool motion = false) {
            CompiledShader cs;
            std::string err;
            u32 code_sz = 0, sph_off = 0;
            std::size_t gpu_sz = 0;
            // The first draw reports the error
            if (!translate_shader(st, cs, err, uint_attr_mask, 0u, fs_rt_mask, extra_outputs, code_sz, sph_off, gpu_sz, motion)) return CompiledShader{};
            if (is_vs && (next_reads & ~cs.output_attr_mask)) {
                extra_outputs = next_reads & ~cs.output_attr_mask;
                if (!translate_shader(st, cs, err, uint_attr_mask, 0u, fs_rt_mask, extra_outputs, code_sz, sph_off, gpu_sz)) return CompiledShader{};
            }
            ShaderParts::Key key{hash_spirv(cs.spirv), is_vs ? VK_SHADER_STAGE_VERTEX_BIT : VK_SHADER_STAGE_FRAGMENT_BIT};
            shader_parts.enqueue(key, std::move(cs.spirv), likely);
            return cs;
        };
        const CompiledShader usual = enqueue(0u, 0xFFu, true);
        constexpr u32 kBoneIndices = 1u << 2;  // Integer attribute of the animated models
        if (is_vs && (usual.input_attr_mask & kBoneIndices)) enqueue(kBoneIndices, 0xFFu, false);
        if (!is_vs && usual.output_attr_mask != 0) enqueue(0u, 0u, false);  // Depth only, for shadows
        // Those that the game has for the depth of the scene give no more than the place in one or two textures
        constexpr u32 kTexturePlaces = 0b11;
        if (scene_upscaler.ready() && (is_vs ? usual.output_attr_mask != 0 && (usual.output_attr_mask & ~kTexturePlaces) == 0 : usual.output_attr_mask == 0)) {
            enqueue(0u, 0u, false, true);
            if (is_vs && (usual.input_attr_mask & kBoneIndices)) enqueue(kBoneIndices, 0u, false, true);
        }
        return usual.input_attr_mask;
    }

    void compile_ahead(const NvnProgram& program) {
        u32 next_reads = 0;
        for (const NvnProgramStage& st : std::views::reverse(program.stages)) next_reads = compile_ahead(st, next_reads);  // The fragment shader comes last
    }

    // The masks of the attributes have 16 bits, one for each that a draw can have.
    // The ones with `motion` come after the first one without it, and there may be none.
    VkShaderModule compile_and_cache_shader(NvnProgramStage& st, u32 uint_attr_mask, u32 sint_attr_mask, u32 fs_rt_mask, u32 extra_outputs = 0, bool motion = false) {
        const u64 var_key = (st.stage == MaxwellStage::Fragment)
                                ? static_cast<u64>(fs_rt_mask)
                                : ((static_cast<u64>(extra_outputs) << 32) | (static_cast<u64>(uint_attr_mask) << 16) | sint_attr_mask);
        auto& variants = motion ? st.motion_variants : st.variants;
        auto vit = variants.find(var_key);
        if (vit != variants.end()) return vit->second;
        if (st.ctrl_va < 0x10000ULL || st.gpu_data < 0x10000ULL) return VK_NULL_HANDLE;

        // Read code size & hash ctrl+code for fast shader deduplication!
        u32 code_sz = 0, sph_off = 0;
        std::size_t gpu_sz = 0;
        CompiledShader local_compiled;
        std::string err;
        if (!translate_shader(st, local_compiled, err, uint_attr_mask, sint_attr_mask, fs_rt_mask, extra_outputs, code_sz, sph_off, gpu_sz, motion)) {
            if (motion) return variants[var_key] = VK_NULL_HANDLE;
            std::fprintf(stderr, "[b2_gfx] Shader compile error (ctrl=0x%llx, gpu=0x%llx): %s\n",
                         static_cast<unsigned long long>(st.ctrl_va),
                         static_cast<unsigned long long>(st.gpu_data), err.c_str());
            return VK_NULL_HANDLE;
        }
        if (st.compiled.spirv.empty()) {
            st.compiled = local_compiled;
            st.stage = local_compiled.stage;
        }
        if (local_compiled.num_unsupported > 0) {
            std::fprintf(stderr, "[b2_gfx] WARNING: Shader (stage=%u, ctrl=0x%llx) had %u/%u unsupported SASS insns:",
                         static_cast<unsigned>(local_compiled.stage), static_cast<unsigned long long>(st.ctrl_va),
                         local_compiled.num_unsupported, local_compiled.num_insns);
            for (u64 raw : local_compiled.unsupported_insns) {
                std::fprintf(stderr, " 0x%016llx(top16=0x%04x)", static_cast<unsigned long long>(raw),
                             static_cast<unsigned>(raw >> 48));
            }
            std::fprintf(stderr, "\n");
        }

        // Hash SPIR-V binary for VkShaderModule cache
        const u64 h = hash_spirv(local_compiled.spirv);
        const auto& cfg = nvn_config();
        if (!cfg.dump_gfx_dir.empty() && shader_mod_cache.find(h) == shader_mod_cache.end()) {
            std::error_code ec;
            std::filesystem::create_directories(cfg.dump_gfx_dir, ec);
            char spv_name[96];
            std::snprintf(spv_name, sizeof(spv_name), "%s_%016llx.spv",
                          local_compiled.stage == MaxwellStage::Vertex ? "vs" : "fs",
                          static_cast<unsigned long long>(h));
            std::ofstream sf(std::filesystem::path(cfg.dump_gfx_dir) / spv_name, std::ios::binary);
            if (sf) {
                sf.write(reinterpret_cast<const char*>(local_compiled.spirv.data()),
                         static_cast<std::streamsize>(local_compiled.spirv.size() * sizeof(u32)));
            }
            if (local_compiled.num_unsupported > 0) {
                std::ofstream uf(std::filesystem::path(cfg.dump_gfx_dir) / "unsupported_sass.txt", std::ios::app);
                if (uf) {
                    char hdr[256];
                    std::snprintf(hdr, sizeof(hdr), "=== SHADER %s hash=%016llx ctrl=0x%llx sph_off=0x%x code_sz=0x%x unsup=%u/%u ===\n",
                                  local_compiled.stage == MaxwellStage::Vertex ? "VS" : "FS",
                                  static_cast<unsigned long long>(h),
                                  static_cast<unsigned long long>(st.ctrl_va),
                                  sph_off, code_sz, local_compiled.num_unsupported, local_compiled.num_insns);
                    uf << hdr;
                    const u8* gd = g_mem_base + st.gpu_data;
                    for (u32 w = 0; w < 20; ++w) {
                        u32 sw = 0;
                        std::memcpy(&sw, gd + sph_off + w * 4, 4);
                        char sb[48];
                        std::snprintf(sb, sizeof(sb), "  sph[%02u] = 0x%08x\n", w, sw);
                        uf << sb;
                    }
                    const std::size_t s0 = sph_off + 0x50;
                    const std::size_t s1 = std::min(s0 + code_sz, gpu_sz);
                    for (std::size_t off = s0; off + 8 <= s1; off += 8) {
                        const u32 rel = static_cast<u32>(off - s0);
                        if ((rel % 32u) == 0u) continue;
                        u64 raw = 0;
                        std::memcpy(&raw, gd + off, 8);
                        if (raw == 0) continue;
                        bool is_u = false;
                        for (u64 ur : local_compiled.unsupported_insns) {
                            if (ur == raw) { is_u = true; break; }
                        }
                        char lb[96];
                        std::snprintf(lb, sizeof(lb), "  0x%04x: 0x%016llx (top16=0x%04x)%s\n",
                                      rel, static_cast<unsigned long long>(raw),
                                      static_cast<unsigned>(raw >> 48), is_u ? "  <-- UNSUP" : "");
                        uf << lb;
                    }
                }
            }
        }
        VkShaderModule mod = VK_NULL_HANDLE;
        auto it = shader_mod_cache.find(h);
        if (it != shader_mod_cache.end()) {
            mod = it->second;
        } else {
            auto smci = vk_init<VkShaderModuleCreateInfo>(VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
            smci.codeSize = local_compiled.spirv.size() * sizeof(u32);
            smci.pCode = local_compiled.spirv.data();
            if (vkCreateShaderModule(vk.device(), &smci, nullptr, &mod) != VK_SUCCESS) {
                std::fprintf(stderr, "[b2_gfx] vkCreateShaderModule failed!\n");
                return VK_NULL_HANDLE;
            }
            shader_mod_cache[h] = mod;
            shader_mod_hashes[mod] = h;
        }
        if (var_key == 0 && !motion) st.module = mod;
        if (st.shader_hash == 0) st.shader_hash = h;
        variants[var_key] = mod;
        return mod;
    }

    // Shader inputs the game leaves without an attribute read (0, 0, 0, 1) on the console. They get a one-component
    // attribute over the zeroed start of ring_buf, since Vulkan fills the missing components with (0, 0, 1).
    struct MissingInputs {
        u32 locations = 0;
        u32 binding = 0;  // First stream that no attribute uses
    };
    template <typename GetAttrib>
    static MissingInputs find_missing_inputs(u32 vs_input_mask, u32 num_attribs, GetAttrib&& get_attrib) {
        u32 supplied = 0, streams = 0;
        for (u32 i = 0; i < num_attribs && i < 16; ++i) {
            const PackedVertexAttrib a = get_attrib(i);
            if (!a.valid()) continue;
            streams |= 1u << a.stream();
            if (nvn_format_info(a.format()).vk_format != VK_FORMAT_UNDEFINED) supplied |= 1u << i;
        }
        MissingInputs m{vs_input_mask & ~supplied & 0xFFFFu, static_cast<u32>(std::countr_one(streams))};
        if (m.binding >= 16u) m.locations = 0;
        return m;
    }

    // Builds a pipeline from its compiled shaders. `full` describes the whole pipeline, and only its vertex input and
    // color output are created here, which needs no compilation.
    VkPipeline link_pipeline(const PipelineKey& key, const VkGraphicsPipelineCreateInfo& full) {
        const VkPipeline vs = shader_parts.get({shader_mod_hashes[key.vs], VK_SHADER_STAGE_VERTEX_BIT, key.poly_mode, key.depth_clamp}, key.vs);
        const VkPipeline fs = shader_parts.get({shader_mod_hashes[key.fs], VK_SHADER_STAGE_FRAGMENT_BIT}, key.fs);
        if (!vs || !fs) return VK_NULL_HANDLE;

        auto lib = vk_init<VkGraphicsPipelineLibraryCreateInfoEXT>(VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT);
        lib.pNext = full.pNext;
        lib.flags = VK_GRAPHICS_PIPELINE_LIBRARY_VERTEX_INPUT_INTERFACE_BIT_EXT |
                    VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_OUTPUT_INTERFACE_BIT_EXT;
        auto ici = vk_init<VkGraphicsPipelineCreateInfo>(VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);
        ici.pNext = &lib;
        ici.flags = VK_PIPELINE_CREATE_LIBRARY_BIT_KHR;
        ici.pVertexInputState = full.pVertexInputState;
        ici.pInputAssemblyState = full.pInputAssemblyState;
        ici.pMultisampleState = full.pMultisampleState;
        ici.pColorBlendState = full.pColorBlendState;
        ici.pDynamicState = full.pDynamicState;
        VkPipeline interface_part = VK_NULL_HANDLE;
        if (vkCreateGraphicsPipelines(vk.device(), VK_NULL_HANDLE, 1, &ici, nullptr, &interface_part) != VK_SUCCESS) return VK_NULL_HANDLE;
        interface_parts.push_back(interface_part);

        const VkPipeline parts[] = {interface_part, vs, fs};
        auto plci = vk_init<VkPipelineLibraryCreateInfoKHR>(VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR);
        plci.libraryCount = static_cast<u32>(std::size(parts));
        plci.pLibraries = parts;
        auto gpci = vk_init<VkGraphicsPipelineCreateInfo>(VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);
        gpci.pNext = &plci;
        gpci.layout = full.layout;
        VkPipeline pipe = VK_NULL_HANDLE;
        if (vkCreateGraphicsPipelines(vk.device(), VK_NULL_HANDLE, 1, &gpci, nullptr, &pipe) != VK_SUCCESS) return VK_NULL_HANDLE;
        return pipe;
    }

    VkPipeline get_or_create_pipeline(const PipelineKey& key) {
        auto it = pipeline_cache.find(key);
        if (it != pipeline_cache.end()) return it->second;

        VkPipelineShaderStageCreateInfo stages[2]{};
        stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = key.vs;
        stages[0].pName = "main";
        stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = key.fs;
        stages[1].pName = "main";

        // Vertex input bindings & attributes
        std::vector<VkVertexInputBindingDescription> vbinds;
        std::vector<VkVertexInputAttributeDescription> vattrs;
        u32 used_stream_mask = 0;
        for (u32 i = 0; i < key.num_attribs && i < 16; ++i) {
            if ((key.vs_input_mask & (1u << i)) == 0u) continue;
            PackedVertexAttrib a{key.attrib_raw[i]};
            if (!a.valid()) continue;
            const auto fi = nvn_format_info(a.format());
            if (fi.vk_format == VK_FORMAT_UNDEFINED) continue;
            VkVertexInputAttributeDescription ad{};
            ad.location = i;
            ad.binding = a.stream();
            ad.format = fi.vk_format;
            ad.offset = a.rel_offset();
            vattrs.push_back(ad);
            used_stream_mask |= (1u << a.stream());
        }
        const MissingInputs missing = find_missing_inputs(key.vs_input_mask, key.num_attribs, [&](u32 i) { return PackedVertexAttrib{key.attrib_raw[i]}; });
        for (u32 i = 0; i < 16; ++i) {
            if (missing.locations & (1u << i)) vattrs.push_back({i, missing.binding, VK_FORMAT_R32_SFLOAT, 0});
        }
        if (missing.locations) vbinds.push_back({missing.binding, 0, VK_VERTEX_INPUT_RATE_VERTEX});
        for (u32 s = 0; s < 16; ++s) {
            if (!(used_stream_mask & (1u << s))) continue;
            PackedVertexStream st{};
            if (s < key.num_streams) std::memcpy(&st, &key.stream_raw[s], 8);
            VkVertexInputBindingDescription bd{};
            bd.binding = s;
            bd.stride = st.stride;
            bd.inputRate = (st.divisor > 0) ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX;
            vbinds.push_back(bd);
        }

        auto vis = vk_init<VkPipelineVertexInputStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO);
        vis.vertexBindingDescriptionCount = static_cast<u32>(vbinds.size());
        vis.pVertexBindingDescriptions = vbinds.data();
        vis.vertexAttributeDescriptionCount = static_cast<u32>(vattrs.size());
        vis.pVertexAttributeDescriptions = vattrs.data();

        auto ias = vk_init<VkPipelineInputAssemblyStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO);
        ias.topology = (key.prim_class == 0) ? VK_PRIMITIVE_TOPOLOGY_POINT_LIST
                     : (key.prim_class == 1) ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST
                                             : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        ias.primitiveRestartEnable = VK_FALSE;

        auto vps = vk_init<VkPipelineViewportStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO);
        vps.viewportCount = 1;
        vps.scissorCount = 1;

        const auto ras = rasterization_state(key.poly_mode, key.depth_clamp != 0);

        auto mss = vk_init<VkPipelineMultisampleStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO);
        mss.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

        auto dss = vk_init<VkPipelineDepthStencilStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO);

        // The shaders have no second color output, so without dualSrcBlend its factors can use the first one
        const auto blend_factor = [&](u32 f) {
            return nvn_blend_factor_to_vk((f >= 17u && f <= 20u && !vk.features().dualSrcBlend) ? f - 14u : f);
        };
        std::array<VkPipelineColorBlendAttachmentState, 8> cbas{};
        PackedChannelMask cm{key.color_masks};
        for (u32 i = 0; i < key.num_colors && i < 8; ++i) {
            auto& cb = cbas[i];
            const auto& b = key.blends[i];
            cb.blendEnable = ((key.blend_enables >> i) & 1u) ? VK_TRUE : VK_FALSE;
            cb.srcColorBlendFactor = blend_factor(b.src_c);
            cb.dstColorBlendFactor = blend_factor(b.dst_c);
            cb.colorBlendOp = nvn_blend_op_to_vk(b.eq_c);
            cb.srcAlphaBlendFactor = blend_factor(b.src_a);
            cb.dstAlphaBlendFactor = blend_factor(b.dst_a);
            cb.alphaBlendOp = nvn_blend_op_to_vk(b.eq_a);
            cb.colorWriteMask = cm.vk_mask(i);
        }

        auto cbs = vk_init<VkPipelineColorBlendStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO);
        cbs.attachmentCount = key.num_colors;
        cbs.pAttachments = cbas.data();

        auto dyn = vk_init<VkPipelineDynamicStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO);
        dyn.dynamicStateCount = static_cast<u32>(std::size(kPipelineDynamicStates));
        dyn.pDynamicStates = kPipelineDynamicStates;

        auto prci = vk_init<VkPipelineRenderingCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO);
        prci.colorAttachmentCount = key.num_colors;
        prci.pColorAttachmentFormats = key.color_fmts.data();
        prci.depthAttachmentFormat = key.depth_fmt;
        prci.stencilAttachmentFormat = key.stencil_fmt;

        auto gpci = vk_init<VkGraphicsPipelineCreateInfo>(VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);
        gpci.pNext = &prci;
        gpci.stageCount = (key.fs != VK_NULL_HANDLE) ? 2u : 1u;
        gpci.pStages = stages;
        gpci.pVertexInputState = &vis;
        gpci.pInputAssemblyState = &ias;
        gpci.pViewportState = &vps;
        gpci.pRasterizationState = &ras;
        gpci.pMultisampleState = &mss;
        gpci.pDepthStencilState = &dss;
        gpci.pColorBlendState = &cbs;
        gpci.pDynamicState = &dyn;
        gpci.layout = pipeline_layout;

        VkPipeline pipe = VK_NULL_HANDLE;
        if (vk.has_pipeline_library()) pipe = link_pipeline(key, gpci);
        if (pipe == VK_NULL_HANDLE &&
            vkCreateGraphicsPipelines(vk.device(), VK_NULL_HANDLE, 1, &gpci, nullptr, &pipe) != VK_SUCCESS) {
            std::fprintf(stderr, "[b2_gfx] WARNING: vkCreateGraphicsPipelines failed!\n");
            return VK_NULL_HANDLE;
        }
        pipeline_cache[key] = pipe;
        return pipe;
    }

    // -------------------------------------------------------------------------
    // Execute Recorded Command Streams on Real Vulkan 1.3 Queue!
    // -------------------------------------------------------------------------
    void submit_commands(u32 num_handles, const u64* handles) {
        ensure_init();
        if (num_handles == 0) return;
        const auto t_sub_start = SteadyClock::now();
        ++prof_submits;
        VkDevice dev = vk.device();
        if (handed_over.draws != VK_NULL_HANDLE) close_pictures();  // Two submissions for one picture
        prepare_buttons();
        ++picture_serial;
        layouts_before.clear();
        if (notes_uses) ++noted_submissions;
        if (!redraws) usual_copy_before = usual_copy_in;
        std::shared_ptr<PictureValues> values = presenter ? presenter->spare_values() : nullptr;
        bool only_once = false;  // See GamePicture
        FrameSlot& slot = frame_slots[cur_slot];
        VkCommandBuffer frame_cmd = slot.cmd;
        VkFence frame_fence = slot.cmd_fence;
        VkDescriptorPool frame_ubo_pool = slot.ubo_pool;
        ring_slice_base = slot.ring_base;
        ring_slice_end = slot.ring_end;

        const auto t_w0 = SteadyClock::now();
        wait_for_fence(frame_fence);
        prof_wait_ms += std::chrono::duration<double, std::milli>(SteadyClock::now() - t_w0).count();
        // Complete any GPU->CPU linear texture readbacks from this slot's finished submission (zero stall!)
        drain_slot_readbacks(slot);
        vkResetFences(dev, 1, &frame_fence);
        if (presenter) {
            wait_for_fence(slot.results_fence);
            vkResetFences(dev, 1, &slot.results_fence);
        }
        vkResetDescriptorPool(dev, frame_ubo_pool, 0);
        if (texture_decoder.ready()) texture_decoder.begin(cur_slot);
        if (ambient_occlusion.ready()) ambient_occlusion.begin(cur_slot);
        vkResetCommandBuffer(frame_cmd, 0);
        ring_cursor = ring_slice_base;

        auto bi = vk_init<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
        bi.flags = presenter ? VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT : VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(frame_cmd, &bi);

        // Bind bindless texture/sampler set ONCE per command buffer!
        vkCmdBindDescriptorSets(frame_cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout,
                                2, 1, &bindless_set, 0, nullptr);

        // Flush ONLY pending dirty CPU textures (O(dirty) instead of O(all textures)!)
        const auto t_tex0 = SteadyClock::now();
        if (!dirty_tex_queue.empty()) {
            std::vector<u64> pending;
            pending.swap(dirty_tex_queue);
            // More than half of the ring slice goes in several submissions. The GPU copies one half of the slice while
            // the CPU converts the next textures into the other half.
            const u64 half_size = (ring_slice_end - ring_slice_base) / 2u;
            u64 part_begin = ring_slice_base, part_end = ring_slice_base + half_size;
            bool split = false;
            decoded_bytes = 0;
            for (u64 tva : pending) {
                auto tit = textures.find(tva);
                if (tit == textures.end()) continue;
                auto& t = tit->second;
                if (!t.dirty_cpu_upload || t.image == VK_NULL_HANDLE) continue;
                const u64 size = upload_size(t);
                if (ring_cursor + size > part_end) {
                    convert_texture_rows(pending_rows);
                    decode_textures(frame_cmd);
                    vkEndCommandBuffer(frame_cmd);
                    auto si = vk_init<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
                    si.commandBufferCount = 1;
                    si.pCommandBuffers = &frame_cmd;
                    close_pictures();
                    only_once = true;
                    const VkResult sr = vk.submit(1, &si, frame_fence);
                    if (sr != VK_SUCCESS) {
                        std::fprintf(stderr, "[b2_gfx] ERROR: vkQueueSubmit (tex upload) failed: %d\n", static_cast<int>(sr));
                    }
                    std::swap(slot.cmd, slot.spare_cmd);
                    std::swap(slot.cmd_fence, slot.spare_fence);
                    frame_cmd = slot.cmd;
                    frame_fence = slot.cmd_fence;
                    split = true;

                    // A texture larger than one half gets the whole slice, once the GPU is done with all of it.
                    const bool had_whole = part_end - part_begin > half_size;
                    const bool needs_whole = size > half_size;
                    if (had_whole || needs_whole) vkWaitForFences(dev, 1, &slot.spare_fence, VK_TRUE, UINT64_MAX);
                    const bool upper = !had_whole && !needs_whole && part_begin == ring_slice_base;
                    part_begin = upper ? ring_slice_base + half_size : ring_slice_base;
                    part_end = needs_whole ? ring_slice_end : part_begin + half_size;
                    ring_cursor = part_begin;

                    vkWaitForFences(dev, 1, &frame_fence, VK_TRUE, UINT64_MAX);
                    vkResetFences(dev, 1, &frame_fence);
                    vkResetCommandBuffer(frame_cmd, 0);
                    vkBeginCommandBuffer(frame_cmd, &bi);
                    vkCmdBindDescriptorSets(frame_cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout,
                                            2, 1, &bindless_set, 0, nullptr);
                }
                upload_texture_from_cpu(frame_cmd, t);
            }
            convert_texture_rows(pending_rows);
            decode_textures(frame_cmd);
            if (split) vkWaitForFences(dev, 1, &slot.spare_fence, VK_TRUE, UINT64_MAX);  // The draws may use the whole slice
            constexpr u64 kMuchToUpload = 8ULL << 20;  // It would be uploaded again each time the picture is drawn
            if (ring_cursor - ring_slice_base + decoded_bytes > kMuchToUpload) only_once = true;
        }
        // The submission that this one waited for, and all before it, are done
        larger_pictures.work({slot.submit_serial, last_submit.serial + 1});
        prof_tex_ms += std::chrono::duration<double, std::milli>(SteadyClock::now() - t_tex0).count();

        // Per-submit deduplication cache for UBO/VB/IB ring uploads (guest memory is immutable during submit_commands!)
        std::unordered_map<u64, u64> frame_copy_cache;
        frame_copy_cache.reserve(2048);
        u32 ubo_sets_used = 0;

        auto ring_upload_cached = [&](u64 gpu_addr, const u8* hptr, u64 cpy_sz, u64 align) -> u64 {
            const u64 alloc_sz = std::max<u64>(align, (cpy_sz + align - 1ULL) & ~(align - 1ULL));
            const u64 key = gpu_addr ^ (alloc_sz * 0x9E3779B97F4A7C15ULL) ^ (align << 56);
            auto cit = frame_copy_cache.find(key);
            if (cit != frame_copy_cache.end()) return cit->second;
            const u64 roff = ring_alloc(alloc_sz, align);
            std::memcpy(ring_mapped + roff, hptr, static_cast<std::size_t>(cpy_sz));
            frame_copy_cache.emplace(key, roff);
            return roff;
        };

        // Active GPU pipeline state during replay
        struct BoundUbo { u64 gpu_addr = 0; u64 size = 0; };
        struct BoundVb  { u64 gpu_addr = 0; u64 size = 0; };
        struct StageBindings {
            NvnProgramStage* prog_stage = nullptr;
            std::array<BoundUbo, 14> ubos{};       // index 0..13 -> c[3..16]
            std::array<u64, 32> tex_handles{};     // slot 0..31 -> c[2][0x20 + slot*8]
            bool ubo_dirty = true;
            bool tex_dirty = true;
            u64 cached_c2_off = 0;
            u32 cached_mask = 0;
            VkDescriptorSet cached_ds = VK_NULL_HANDLE;
            std::array<u32, PictureValues::kBanks> values = PictureValues::Bound{}.bank[0];  // What `values` has for each bank
            struct Data { u64 place = 0, size = 0; const u8* from = nullptr; };
            std::array<Data, PictureValues::kBanks> data{};  // Where each one is in the ring
        };

        StageBindings vs_state{}, fs_state{};

        // For SceneUpscaler
        bool in_scene = upscaler != nullptr;             // Until the scene is finished
        bool has_result = false;                         // From then on there is a larger one
        std::optional<SceneUpscaler::Scene> scene;       // Once the camera is known
        NvnTexture* scene_depth = nullptr;
        bool has_motion = false;                         // Whether something was drawn to motion_target(), for the depth that is there now
        bool wants_motion = false, draws_motion = false, is_shifted = false, reads_result = false;  // Of the draw
        VkDescriptorSet now_of_before = VK_NULL_HANDLE;  // The set of the vertex shader for which the other one is bound
        std::unordered_map<u64, u64> places_before;      // The place of the same values in the picture that was shown before
        VkPipeline last_pipe = VK_NULL_HANDLE;
        VkPipeline cached_pipe = VK_NULL_HANDLE, not_under_black_pipe = VK_NULL_HANDLE;
        u32 last_prim = 0xFFFFFFFFu;
        bool pipe_dirty = true;
        bool dyn_all_dirty = true;
        bool dyn_vp_dirty = true;
        bool dyn_sc_dirty = true;
        bool dyn_blend_dirty = true;
        bool dyn_poly_dirty = true;
        bool dyn_ds_dirty = true;
        bool dyn_pc_dirty = true;
        std::array<BoundVb, 16> vbs{};
        std::array<PackedVertexAttrib, 16> cur_attribs{};
        u32 cur_num_attribs = 0;
        std::array<PackedVertexStream, 16> cur_streams{};
        u32 cur_num_streams = 0;
        std::array<PackedBlendState, 8> cur_blends{};
        for (auto& b : cur_blends) b.set_defaults();
        PackedColorState cur_color{};
        cur_color.set_defaults();
        PackedChannelMask cur_cmask{};
        cur_cmask.set_defaults();
        PackedDepthStencil cur_ds{};
        cur_ds.set_defaults();
        PackedPolygonState cur_poly{};
        cur_poly.set_defaults();
        PackedMultisample cur_ms{};
        cur_ms.set_defaults();

        float vp_x = 0, vp_y = 0, vp_w = 1280, vp_h = 720;
        float depth_near = 0.0f, depth_far = 1.0f;
        bool depth_bounds_en = false;
        float depth_bounds_min = 0.0f, depth_bounds_max = 1.0f;
        i32 sc_x = 0, sc_y = 0, sc_w = 1280, sc_h = 720;
        float blend_const[4]{0, 0, 0, 0};
        float alpha_ref = 0.0f;
        u32 stencil_ref_f = 0, stencil_ref_b = 0;
        u32 stencil_wmask_f = 0xFF, stencil_wmask_b = 0xFF;
        u32 stencil_cmask_f = 0xFF, stencil_cmask_b = 0xFF;
        float poly_off_factor = 0.0f, poly_off_units = 0.0f, poly_off_clamp = 0.0f;
        bool raster_discard = false;
        bool depth_clamp = false;

        u32 cur_num_rts = 0;
        std::array<NvnTexture*, 8> cur_rts{};
        std::array<VkImageView, 8> cur_rt_views{};
        std::array<u32, 8> cur_rt_mip{};
        std::array<u32, 8> cur_rt_layer{};
        NvnTexture* cur_ds_tex = nullptr;
        VkImageView cur_ds_view = VK_NULL_HANDLE;
        u32 cur_fb_w = kGameWidth, cur_fb_h = kGameHeight;
        PictureScale cur_scale;
        bool rendering_active = false;
        bool tex_layouts_dirty = true;

        auto end_rendering = [&]() {
            if (rendering_active) {
                vkCmdEndRendering(frame_cmd);
                rendering_active = false;
            }
        };

        // Samples-passed counter: queries [counter_first_query, query_next) are the segments since the last reset
        // and, while counting_samples is set, query_next is open.
        u32 query_next = 0;
        u32 counter_first_query = 0;
        u64 counter_base = 0;
        bool counting_samples = false;
        const VkQueryControlFlags query_flags = vk.features().occlusionQueryPrecise ? VK_QUERY_CONTROL_PRECISE_BIT : 0u;
        auto begin_sample_query = [&]() {
            slot.query_scales[query_next] = cur_scale;
            vkCmdResetQueryPool(frame_cmd, slot.query_pool, query_next, 1);
            vkCmdBeginQuery(frame_cmd, slot.query_pool, query_next, query_flags);
        };
        auto end_sample_query = [&]() {
            vkCmdEndQuery(frame_cmd, slot.query_pool, query_next);
            ++query_next;
        };
        // The game reads the counts while the picture is drawn again, and with it the queries start again
        auto copy_sample_counts = [&]() {
            if (!presenter || query_next == 0) return;
            vkCmdCopyQueryPoolResults(frame_cmd, slot.query_pool, 0, query_next, slot.readback_buf, kReadbackBufSize, sizeof(u64),
                                      VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
            make_copies_host_visible(frame_cmd);
        };

        auto is_active_rt = [&](const NvnTexture* t) -> bool {
            if (!t || !t->backing) return false;
            const VkImageBacking* bk = t->backing.get();
            if (cur_ds_tex && cur_ds_tex->backing.get() == bk) return true;
            for (u32 i = 0; i < cur_num_rts; ++i) {
                if (cur_rts[i] && cur_rts[i]->backing.get() == bk) return true;
            }
            return false;
        };

        // In an empty command buffer, with nothing of what the last one had
        const auto start_commands = [&] {
            vkBeginCommandBuffer(frame_cmd, &bi);
            if (counting_samples) begin_sample_query();
            vkCmdBindDescriptorSets(frame_cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout,
                                    2, 1, &bindless_set, 0, nullptr);
            last_pipe = VK_NULL_HANDLE;
            cached_pipe = VK_NULL_HANDLE;
            last_prim = 0xFFFFFFFFu;
            pipe_dirty = true;
            tex_layouts_dirty = true;
            dyn_all_dirty = dyn_vp_dirty = dyn_sc_dirty = dyn_blend_dirty = dyn_poly_dirty = dyn_ds_dirty = dyn_pc_dirty = true;
            vs_state.ubo_dirty = vs_state.tex_dirty = true; vs_state.cached_ds = VK_NULL_HANDLE;
            fs_state.ubo_dirty = fs_state.tex_dirty = true; fs_state.cached_ds = VK_NULL_HANDLE;
            now_of_before = VK_NULL_HANDLE;
        };
        // What there is until now
        const auto open_picture = [&] {
            GamePicture p;
            p.draws = slot.cmd;
            if (frame_cmd != slot.cmd) {
                p.draws_after = frame_cmd;
                p.scene = scene;
            }
            p.done = frame_fence;
            return p;
        };
        auto flush_mid_submit = [&]() {
            end_rendering();
            if (counting_samples) end_sample_query();
            copy_sample_counts();
            vkEndCommandBuffer(frame_cmd);
            close_pictures();
            values.reset();
            submit_open(open_picture());
            vkWaitForFences(dev, 1, &frame_fence, VK_TRUE, UINT64_MAX);
            drain_slot_readbacks(slot);
            if (counting_samples) counter_base += sum_sample_queries(slot, counter_first_query, query_next - counter_first_query);
            query_next = 0;
            counter_first_query = 0;
            vkResetFences(dev, 1, &frame_fence);
            vkResetDescriptorPool(dev, frame_ubo_pool, 0);
            frame_cmd = slot.cmd;
            vkResetCommandBuffer(frame_cmd, 0);
            ring_cursor = ring_slice_base;
            frame_copy_cache.clear();
            places_before.clear();
            ubo_sets_used = 0;
            in_scene = false;  // The other pictures have what this one lacks
            start_commands();
        };

        // The effects draw small pictures with the depth picture of the screen, which has another scale and is not needed. An upscaler can
        // even make it the smaller of the two, and then it is left out.
        const auto has_depth_of_screen = [&] { return cur_ds_tex && cur_num_rts != 0 && cur_fb_w < cur_ds_tex->width; };
        const auto uses_depth = [&] {
            if (!cur_ds_tex || !cur_ds_tex->image) return false;
            const PictureScale& its = cur_ds_tex->backing->scale;
            return !has_depth_of_screen() || (its.edge_x(cur_ds_tex->width) >= cur_scale.edge_x(cur_fb_w) && its.edge_y(cur_ds_tex->height) >= cur_scale.edge_y(cur_fb_h));
        };
        const auto find_scale = [&] {
            const PictureScale last_scale = cur_scale;
            const PictureScale* scale = nullptr;
            const auto add = [&](const NvnTexture* t, u32 mip) {  // It has to fit in all of them
                if (!t) return;
                const PictureScale& its = t->backing->scale;
                if (!scale || (its.width < scale->width && its.edge_x(std::max(1u, t->width >> mip)) < scale->edge_x(cur_fb_w))) scale = &its;
            };
            for (u32 i = 0; i < cur_num_rts; ++i) add(cur_rts[i], cur_rt_mip[i]);
            if (!has_depth_of_screen()) add(cur_ds_tex, 0);
            cur_scale = scale ? *scale : PictureScale{};
            if (cur_scale == last_scale) return;
            dyn_pc_dirty = dyn_vp_dirty = dyn_sc_dirty = true;
            if (counting_samples) {
                if (query_next + 1u >= kMaxOcclusionQueries) flush_mid_submit();
                end_rendering();
                end_sample_query();
                begin_sample_query();
            }
        };

        // Which size the pictures that are drawn to have, see has_two_sizes
        const RtPayload* targets = nullptr;
        const auto draw_in_size = [&](bool large) {
            const auto fit = [&](NvnTexture*& target, VkImageView& target_view, u64 texture, const PackedTextureView* view) {
                const auto base = target ? textures.find(texture) : textures.end();
                if (base == textures.end() || !has_two_sizes(base->second)) return;
                if (base->second.backing->is_large_now != large) {
                    end_rendering();
                    change_size(frame_cmd, base->second, large, true);
                }
                NvnTexture& now = current(base->second);
                if (&now == target) return;
                end_rendering();
                target = &now;
                target_view = view ? create_custom_view(now, view, false) : now.attach_view;
                tex_layouts_dirty = true;
            };
            for (u32 i = 0; i < cur_num_rts; ++i) fit(cur_rts[i], cur_rt_views[i], targets->rt_tex[i], targets->rt_has_view[i] ? &targets->rt_views[i] : nullptr);
            fit(cur_ds_tex, cur_ds_view, targets->ds_tex, targets->ds_has_view ? &targets->ds_view : nullptr);
        };
        // A draw over all of a picture that takes something of the finished size gives the same size
        const auto fit_draw = [&] {
            const NvnTexture* first = cur_num_rts != 0 ? cur_rts[0] : cur_ds_tex;
            if (scene_scale == screen_scale || !targets || !first || cur_fb_w != kGameWidth || cur_fb_h != kGameHeight) return;
            const bool of_scene = first->backing->scale == scene_scale;
            if (!of_scene && is_window_picture(*first)) return;
            constexpr u32 kAlways = 8;
            const bool solid = cur_num_rts == 0 || (cur_ds_tex && cur_ds.depth_test() && cur_ds.depth_func() != kAlways);
            bool large = !of_scene && !solid;
            for (u32 slots = solid ? 0 : fs_state.prog_stage->compiled.tex_slots; slots != 0 && !large; slots &= slots - 1) {
                const NvnTexture* read = bound_texture(fs_state.tex_handles[static_cast<u32>(std::countr_zero(slots))]);
                large = read && read->backing && read->width == kGameWidth && read->backing->scale == screen_scale;
            }
            if (large != of_scene) return;
            draw_in_size(large);
            find_scale();
        };

        auto begin_rendering_if_needed = [&]() -> bool {
            if (rendering_active) return true;
            std::array<VkRenderingAttachmentInfo, 8> color_atts{};
            u32 valid_rts = 0;
            if (draws_motion && cur_num_rts == 0) {
                if (!has_motion) transition_raw(frame_cmd, scene_upscaler.motion_target(), VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
                auto& motion = color_atts[valid_rts++] = vk_init<VkRenderingAttachmentInfo>(VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO);
                motion.imageView = scene_upscaler.motion_target_view();
                motion.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                motion.loadOp = has_motion ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
                motion.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
                motion.clearValue.color.float32[0] = motion.clearValue.color.float32[1] = SceneUpscaler::kNoMotion;
                has_motion = true;
            }
            for (u32 i = 0; i < cur_num_rts && i < 8; ++i) {
                if (cur_rts[i] && cur_rts[i]->image) {
                    transition_tex(frame_cmd, *cur_rts[i], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
                    cur_rts[i]->backing->is_gpu_written = true;
                    color_atts[valid_rts] = vk_init<VkRenderingAttachmentInfo>(VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO);
                    color_atts[valid_rts].imageView = cur_rt_views[i] ? cur_rt_views[i] : cur_rts[i]->attach_view;
                    color_atts[valid_rts].imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                    color_atts[valid_rts].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
                    color_atts[valid_rts].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
                    ++valid_rts;
                }
            }
            auto depth_att = vk_init<VkRenderingAttachmentInfo>(VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO);
            auto stencil_att = vk_init<VkRenderingAttachmentInfo>(VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO);
            const bool has_d = uses_depth() && cur_ds_tex->is_depth;
            const bool has_s = uses_depth() && cur_ds_tex->is_stencil;
            if (has_d || has_s) {
                transition_tex(frame_cmd, *cur_ds_tex, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
                cur_ds_tex->backing->is_gpu_written = true;
                VkImageView dv = cur_ds_view ? cur_ds_view : cur_ds_tex->attach_view;
                depth_att.imageView = dv;
                depth_att.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
                depth_att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
                depth_att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
                stencil_att = depth_att;
            }
            if (valid_rts == 0 && !has_d && !has_s) return false;

            auto ri = vk_init<VkRenderingInfo>(VK_STRUCTURE_TYPE_RENDERING_INFO);
            ri.renderArea = scaled_rect(cur_scale, 0, 0, std::max(1u, cur_fb_w), std::max(1u, cur_fb_h));
            ri.layerCount = 1;
            ri.colorAttachmentCount = valid_rts;
            ri.pColorAttachments = color_atts.data();
            if (has_d) ri.pDepthAttachment = &depth_att;
            if (has_s) ri.pStencilAttachment = &stencil_att;
            vkCmdBeginRendering(frame_cmd, &ri);
            rendering_active = true;
            return true;
        };

        // On a picture wider than the one of the game, what it places by hand on its 1280x720 pixels goes in the middle
        enum class Place {
            Whole,      // Over the whole picture, stretched like it
            Filled,     // Over the whole picture without stretching: what does not fit is left out above and below
            Middle,     // In the 16:9 middle
            Projected,  // The same through the projection, for a shader that works out from it where to read what is already drawn
            Movie,      // In the 16:9 middle, with black at the sides
        };
        Place cur_place = Place::Whole;
        bool draws_interface = false;  // Only looked at with a better `hud_quality`
        bool draws_solid = false;      // Only looked at with `sharper_textures`
        bool has_shade = false, sees_shade = false;  // Whether the depth of the scene still is the one that `ambient_occlusion` had, and it is for this draw
        const auto in_the_middle = [](Place place) { return place == Place::Middle || place == Place::Movie; };
        const auto is_scene_size = [this](const NvnTexture* texture) {
            return texture && texture->backing && texture->width == kGameWidth && texture->height == kGameHeight && texture->backing->scale == scene_scale;
        };
        const auto is_wide_picture = [](const NvnTexture* texture) { return texture && texture->backing && texture->backing->scale.wide(); };
        auto place_of_draw = [&]() -> Place {
            if (!cur_scale.wide() || cur_fb_w != kGameWidth || cur_fb_h != kGameHeight || cur_ds.depth_test() || cur_num_streams == 0) return Place::Whole;
            // A recorded movie is a rectangle from 0 to 1, and those of the effects go from -1 to 0
            const u32 stride = cur_streams[0].stride;
            const auto texture_in = [&](u32 slot) -> const NvnTexture* { return bound_texture(fs_state.tex_handles[slot]); };
            const auto only_a_color = [](const NvnTexture& texture) { return texture.width <= 16 && texture.height <= 16; };
            const NvnTexture* texture = texture_in(0);
            if (stride == kEffectVertex) {
                // A picture over the whole screen, like the moon at the start of the story. It is told by its format, without smooth
                // transparency: a frame or a glow has it, and is stretched because it must reach the four sides.
                constexpr u32 kDxt1 = 66;
                if (!texture || texture->nvn_format != kDxt1 || only_a_color(*texture)) return Place::Whole;
                const u8* constants = nullptr;
                u64 avail = 0;
                float to_screen[4][4];
                if (!resolve_gpu_addr(vs_state.ubos[7 - 3].gpu_addr, constants, avail) || avail < 2 * sizeof(to_screen)) return Place::Whole;
                std::memcpy(to_screen, constants + sizeof(to_screen), sizeof(to_screen));
                const bool flat = to_screen[3][0] == 0 && to_screen[3][1] == 0 && to_screen[3][2] == 0 && to_screen[3][3] == 1;
                return flat && std::abs(to_screen[0][0]) >= 2 && std::abs(to_screen[1][1]) >= 2 ? Place::Filled : Place::Whole;
            }
            const u8* vertices = nullptr;
            u64 avail = 0;
            if ((stride != kInterfaceVertex && stride != kPlainVertex) || !resolve_gpu_addr(vbs[0].gpu_addr, vertices, avail) || avail < 4 * stride) return Place::Whole;
            float first[2], last[2];  // Opposite corners of the first rectangle
            std::memcpy(first, vertices, sizeof(first));
            std::memcpy(last, vertices + 3 * stride, sizeof(last));
            if (stride == kPlainVertex) return first[0] == 0 && first[1] == 0 && last[0] == 1 && last[1] == 1 ? Place::Movie : Place::Whole;
            if (is_wide_picture(texture)) return Place::Whole;  // Something already drawn, like the blurred picture behind the pause menu
            for (u32 slots = fs_state.prog_stage->compiled.tex_slots; slots != 0; slots &= slots - 1) {
                if (is_wide_picture(texture_in(static_cast<u32>(std::countr_zero(slots))))) return Place::Projected;
            }
            const bool whole_screen = std::abs(last[0] - first[0]) >= kGameWidth && std::abs(last[1] - first[1]) >= kGameHeight;
            return whole_screen && texture && only_a_color(*texture) ? Place::Whole : Place::Middle;
        };

        // How a draw changes a picture with more light than white, see PushValues
        struct DrawLight {
            float times = 0, most = 0;
            bool operator==(const DrawLight&) const = default;
        };
        DrawLight cur_light;
        // Of the HUD against the picture. The picture itself is left as it is, because the game also makes the background of menus
        // from it, which would else be changed twice.
        float hud_light = 1;
        if (const ScreenLight& s = vk.screen_light(); hdr && s.hud != s.picture) hud_light = value_for_light(s.hud / s.picture, s.srgb_gamma);
        bool sees_light = false;  // What the shader reads of the 3D scene, see CutPicture
        const auto reads_scene = [&](bool finished = false) -> bool {
            for (u32 slots = fs_state.prog_stage->compiled.tex_slots; slots != 0; slots &= slots - 1) {
                const NvnTexture* texture = bound_texture(fs_state.tex_handles[static_cast<u32>(std::countr_zero(slots))]);
                if (texture && texture->is_scene && (!finished || texture->backing->is_finished)) return true;
            }
            return false;
        };
        // Whether what the shader reads replaces what is there, or is mixed with it in parts that make one whole. In cutscenes seen
        // inside a clock the game draws the finished picture over itself like that. All the rest only adds to the picture.
        const auto replaces = [&] {
            constexpr u8 kSourceAlpha = 5, kOneMinusSourceAlpha = 6, kAdd = 1;
            const PackedBlendState& b = cur_blends[0];
            return !(cur_color.blend_enables & 1u) || (cur_num_streams > 0 && cur_streams[0].stride == kEffectVertex && b.eq_c == kAdd &&
                                                       b.src_c == kSourceAlpha && b.dst_c == kOneMinusSourceAlpha);
        };
        // What the shader reads with its light instead of the copy that the game made of a finished picture, see light_picture
        const VkImageBacking* light_copy = nullptr;
        u32 light_from = 0;
        bool light_goes_on = false;  // The draw goes from one copy to another, see draw_with_light
        const auto find_light = [&] {
            NvnTexture* to = cur_num_rts == 1 ? cur_rts[0] : nullptr;
            NvnTexture* copy = nullptr;
            std::shared_ptr<VkImageBacking> light;
            for (u32 slots = to && replaces() ? fs_state.prog_stage->compiled.tex_slots : 0; slots != 0 && !light; slots &= slots - 1) {
                copy = bound_texture(fs_state.tex_handles[static_cast<u32>(std::countr_zero(slots))]);
                if (copy) light = light_behind(*copy);
            }
            light_goes_on = false;
            u32 from = 0;
            if (light && to->more_light && light->scale == to->backing->scale && has_light_picture(*to)) {
                if (light == to->backing) {  // It cannot be read while it is drawn to
                    end_rendering();
                    keep_light(frame_cmd, light, light_picture);
                    light = light_picture.backing;
                    set_light_behind(*copy->backing, light);
                }
                if (light->layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
                    end_rendering();
                    NvnTexture its;
                    its.backing = light;
                    transition_tex(frame_cmd, its, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
                }
                if (notes_uses) note_use(*light, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, false);
                from = light_place(light);
            } else if (light && !to->more_light && light != light_picture.backing) {
                constexpr u32 kAlways = 8;
                const bool tests = cur_ds_tex && (cur_ds.stencil_test() || (cur_ds.depth_test() && cur_ds.depth_func() != kAlways));
                const auto under = light_behind(*to);  // Not every pixel is drawn, so the light of what was there has to be there first
                light_goes_on = under && !tests && has_light_picture(*to);
                if (light_goes_on && under != light_picture.backing) {
                    end_rendering();
                    keep_light(frame_cmd, under, light_picture);
                }
            }
            const VkImageBacking* now = from != 0 ? copy->backing.get() : nullptr;
            if (now != light_copy || from != light_from) fs_state.tex_dirty = true;
            light_copy = now;
            light_from = from;
        };
        // The game may empty the window to draw the last copy there again
        NvnTexture* last_copy = nullptr;
        const auto before_clear = [&](NvnTexture& window) {
            if (!last_copy || !window.more_light || light_behind(*last_copy) != window.backing || !has_light_picture(window)) return;
            end_rendering();
            keep_light(frame_cmd, window.backing, light_picture);
            set_light_behind(*last_copy->backing, light_picture.backing);
        };
        const auto light_of_draw = [&]() -> DrawLight {
            if (!hdr || cur_num_rts == 0 || !cur_rts[0] || !cur_rts[0]->more_light) return {};
            constexpr float kNoMost = 100;
            if (cur_rts[0]->is_scene) {
                // What is drawn over something was cut before it was mixed, and would look stronger also where the scene is dark. But
                // glass, water or hot air draw a part of the scene again, with its light.
                constexpr u8 kZero = 1, kOne = 2;
                const bool over = (cur_color.blend_enables & 1u) && !(cur_blends[0].src_c == kOne && cur_blends[0].dst_c == kZero);
                return {1, over && !reads_scene() ? 1 : kNoMost};
            }
            // The 3D scene or the finished picture again, with its light. All the rest was made to end at white.
            if (!(cur_color.blend_enables & 1u) || sees_light || light_from != 0) return {1, kNoMost};
            if (hud_light == 1 || cur_num_streams == 0 || cur_streams[0].stride == kPlainVertex) return {1, 1};  // The last is a recorded movie
            const NvnTexture* texture = bound_texture(fs_state.tex_handles[0]);
            const bool scene = texture && texture->backing && texture->backing->is_gpu_written && is_screen_picture(*texture);
            return {scene ? 1 : hud_light, 1};  // The scene again, behind a menu
        };

        // Where the shaders read what the values of a draw were in the picture that was shown before. The presenter puts them there.
        const auto place_before = [&](u32 group, const StageBindings::Data& now) -> u64 {
            if (!values || group == PictureValues::kNone) return now.place;
            const auto [it, is_new] = places_before.try_emplace(now.place);
            if (is_new) {
                it->second = ring_alloc(now.size, 256ULL);
                std::memcpy(ring_mapped + it->second, now.from, now.size);
                values->set_before(group, it->second);
            }
            return it->second;
        };
        const auto bind_values_before = [&] {
            const u32 mask = vs_state.prog_stage->compiled.cbuf_mask & ~(1u << 2);
            if (mask == 0 || now_of_before == vs_state.cached_ds) return;
            VkDescriptorSet ds = VK_NULL_HANDLE;
            auto dsai = vk_init<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
            dsai.descriptorPool = frame_ubo_pool;
            dsai.descriptorSetCount = 1;
            dsai.pSetLayouts = &ubo_set_layouts[0];
            if (vkAllocateDescriptorSets(dev, &dsai, &ds) != VK_SUCCESS) return;
            ++ubo_sets_used;
            std::array<VkDescriptorBufferInfo, 15> places{};
            std::array<VkWriteDescriptorSet, 15> writes{};
            u32 count = 0;
            for (u32 banks = mask; banks != 0; banks &= banks - 1, ++count) {
                const u32 bank = static_cast<u32>(std::countr_zero(banks));
                places[count] = {ring_buf, place_before(vs_state.values[bank], vs_state.data[bank]), 65536ULL};
                writes[count] = vk_init<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
                writes[count].dstSet = ds;
                writes[count].dstBinding = bank;
                writes[count].descriptorCount = 1;
                writes[count].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
                writes[count].pBufferInfo = &places[count];
            }
            vkUpdateDescriptorSets(dev, count, writes.data(), 0, nullptr);
            vkCmdBindDescriptorSets(frame_cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout, kValuesBeforeSet, 1, &ds, 0, nullptr);
            now_of_before = vs_state.cached_ds;
        };

        // Dark smoke is taken from what is there. In 8 bits that ends at black, and the lights drawn later start from there. The 3D
        // scene in floating point would keep less than that, so the same is drawn again and leaves the larger of what is there and 0.
        const auto draw_not_under_black = [&](const auto& draw) {
            if (not_under_black_pipe == VK_NULL_HANDLE) return;
            vkCmdBindPipeline(frame_cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, not_under_black_pipe);
            last_pipe = not_under_black_pipe;
            constexpr DrawLight kBlack{1, 0};
            static_assert(sizeof(kBlack) == sizeof(PushValues) - offsetof(PushValues, light));
            vkCmdPushConstants(frame_cmd, pipeline_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, offsetof(PushValues, light),
                               sizeof(kBlack), &kBlack);
            draw();
            dyn_pc_dirty = true;
        };
        // The game puts its finished 3D scene in the picture of the window. What comes before that goes in a command buffer and the rest
        // in another one, and SceneUpscaler goes between both each time that the picture is drawn.
        const auto upscale_scene = [&] {
            if (!scene || !in_scene || !fs_state.prog_stage->compiled.joins_picture) return;
            NvnTexture* color = bound_texture(fs_state.tex_handles[0]);
            if (!is_scene_size(color) || !scene_depth || !color->backing || color->backing->layout == VK_IMAGE_LAYOUT_UNDEFINED) return;
            if (counting_samples && query_next + 1u >= kMaxOcclusionQueries) return flush_mid_submit();
            end_rendering();
            if (counting_samples) end_sample_query();
            for (NvnTexture* t : {color, scene_depth}) transition_tex(frame_cmd, *t, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            const VkExtent2D size{scene_scale.width, scene_scale.height};
            scene->color = {color->image, color->attach_view, color->vk_format, size};
            scene->depth = {scene_depth->image, scene_depth->sample_view, scene_depth->vk_format, size};
            scene->has_motion = has_motion;
            if (has_motion) {
                transition_raw(frame_cmd, scene_upscaler.motion_target(), VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                               VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            }
            vkEndCommandBuffer(frame_cmd);
            frame_cmd = slot.after_cmd;
            vkResetCommandBuffer(frame_cmd, 0);
            start_commands();
            in_scene = false;
            has_result = true;
        };

        auto prepare_draw = [&](u32 nvn_prim, VkPipeline& out_pipe) -> bool {
            if (!vs_state.prog_stage || !fs_state.prog_stage) return false;
            if (ring_cursor > ring_slice_end - 16ULL * 1024ULL * 1024ULL || ubo_sets_used >= 30000u) {
                flush_mid_submit();
            }
            fit_draw();
            if (upscaler) {
                upscale_scene();
                const NvnTexture* first = cur_num_rts != 0 ? cur_rts[0] : cur_ds_tex;
                const bool shifted = in_scene && cur_ds.depth_test() && is_scene_size(first);
                if (shifted != is_shifted) dyn_pc_dirty = true;
                is_shifted = shifted;
                const bool joins = has_result && fs_state.prog_stage->compiled.joins_picture && is_scene_size(bound_texture(fs_state.tex_handles[0]));
                if (joins != reads_result) fs_state.tex_dirty = true;
                reads_result = joins;
                const bool motion = shifted && cur_num_rts == 0 && cur_ds.depth_write();
                if (motion != wants_motion) pipe_dirty = true;
                wants_motion = motion;
            }
            const bool prim_changed = (nvn_prim != last_prim);
            const VkPrimitiveTopology vk_topo = nvn_prim_to_vk(nvn_prim);
            if (pipe_dirty || prim_changed || cached_pipe == VK_NULL_HANDLE) {
                u32 uint_mask = 0, sint_mask = 0;
                for (u32 i = 0; i < cur_num_attribs && i < 16; ++i) {
                    if (!cur_attribs[i].valid()) continue;
                    const auto fi = nvn_format_info(cur_attribs[i].format());
                    if (vk_format_is_uint(fi.vk_format)) uint_mask |= (1u << i);
                    else if (vk_format_is_sint(fi.vk_format)) sint_mask |= (1u << i);
                }
                u32 active_rt_mask = 0;
                for (u32 i = 0; i < cur_num_rts && i < 8; ++i) {
                    if (cur_rts[i] && cur_rts[i]->image) active_rt_mask |= (1u << i);
                }
                VkShaderModule vs_mod = compile_and_cache_shader(*vs_state.prog_stage, uint_mask, sint_mask, 0xFFu);
                VkShaderModule fs_mod = compile_and_cache_shader(*fs_state.prog_stage, 0u, 0u, active_rt_mask);
                if (!vs_mod || !fs_mod) return false;
                // `compiled` is of the first variant, which never has extra outputs
                const u32 not_written = fs_state.prog_stage->compiled.input_attr_mask & ~vs_state.prog_stage->compiled.output_attr_mask;
                if (not_written) {
                    vs_mod = compile_and_cache_shader(*vs_state.prog_stage, uint_mask, sint_mask, 0xFFu, not_written);
                    if (!vs_mod) return false;
                }

                bool motion = wants_motion;
                if (motion) {
                    const VkShaderModule vs_motion = compile_and_cache_shader(*vs_state.prog_stage, uint_mask, sint_mask, 0xFFu, not_written, true);
                    const VkShaderModule fs_motion = compile_and_cache_shader(*fs_state.prog_stage, 0u, 0u, active_rt_mask, 0u, true);
                    motion = vs_motion && fs_motion;
                    if (motion) {
                        vs_mod = vs_motion;
                        fs_mod = fs_motion;
                    }
                }
                if (motion != draws_motion) end_rendering();
                draws_motion = motion;

                // Build PipelineKey & fetch/compile pipeline
                PipelineKey pk{};
                pk.vs = vs_mod;
                pk.fs = fs_mod;
                u32 rc = 0;
                for (u32 i = 0; i < cur_num_rts && i < 8; ++i) {
                    if (cur_rts[i] && cur_rts[i]->image) pk.color_fmts[rc++] = cur_rts[i]->vk_format;
                }
                pk.num_colors = rc;
                if (uses_depth()) {
                    if (cur_ds_tex->is_depth) pk.depth_fmt = cur_ds_tex->vk_format;
                    if (cur_ds_tex->is_stencil) pk.stencil_fmt = cur_ds_tex->vk_format;
                }
                pk.samples = 1;
                pk.prim_class = (vk_topo == VK_PRIMITIVE_TOPOLOGY_POINT_LIST) ? 0u
                              : (vk_topo == VK_PRIMITIVE_TOPOLOGY_LINE_LIST || vk_topo == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP) ? 1u
                              : 2u;
                pk.poly_mode = vk.features().fillModeNonSolid ? cur_poly.polygon_mode : 2u;
                pk.blend_enables = cur_color.blend_enables;
                pk.depth_clamp = (depth_clamp && vk.features().depthClamp) ? 1u : 0u;
                pk.color_masks = cur_cmask.masks;
                pk.blends = cur_blends;
                pk.num_attribs = cur_num_attribs;
                if (motion) {
                    pk.color_fmts[0] = SceneUpscaler::kMotionFormat;
                    pk.num_colors = 1;
                    pk.blend_enables = 0;
                    pk.color_masks |= 0xF;
                }
                pk.vs_input_mask = vs_state.prog_stage->compiled.input_attr_mask;
                for (u32 i = 0; i < cur_num_attribs; ++i) pk.attrib_raw[i] = cur_attribs[i].raw;
                pk.num_streams = cur_num_streams;
                for (u32 i = 0; i < cur_num_streams; ++i) std::memcpy(&pk.stream_raw[i], &cur_streams[i], 8);

                cached_pipe = get_or_create_pipeline(pk);
                if (!cached_pipe) return false;
                // See draw_not_under_black
                constexpr u8 kZero = 1, kOne = 2, kAdd = 1, kSubtract = 2, kReverseSubtract = 3, kMax = 5;
                not_under_black_pipe = VK_NULL_HANDLE;
                const bool over_scene = scene_light && cur_num_rts && cur_rts[0] && cur_rts[0]->is_scene && (cur_color.blend_enables & 1u);
                if (PackedBlendState& b = pk.blends[0]; over_scene && (b.eq_c == kSubtract || b.eq_c == kReverseSubtract)) {
                    b.eq_c = kMax;
                    b.eq_a = kAdd;
                    b.src_a = kZero;
                    b.dst_a = kOne;
                    not_under_black_pipe = get_or_create_pipeline(pk);
                }
                pipe_dirty = false;
            }

            if (scene_light) {
                const NvnTexture* to = cur_num_rts ? cur_rts[0] : nullptr;
                // In some cutscenes the game takes the finished picture out into two of these and brings it back with smoother edges
                const bool now = to && (to->is_scene || (to->more_light && (fs_state.prog_stage->compiled.joins_picture ||
                                                                            (replaces() && reads_scene(true)))));
                if (to && to->is_scene && to->backing->is_finished && !reads_scene(true)) to->backing->is_finished = false;
                if (now != sees_light) fs_state.tex_dirty = true;
                ++cut_draw;
                sees_light = now;
            }

            if (hdr && !scene_light) find_light();

            // Transition any sampled textures bound in VS/FS c[2] to SHADER_READ_ONLY_OPTIMAL BEFORE BeginRendering!
            auto prep_stage_textures = [&](const StageBindings& sb) {
                if (!sb.prog_stage || !sb.prog_stage->compiled.tex_used) return;
                for (u32 slot_i = 0; slot_i < 32; ++slot_i) {
                    const u64 h = sb.tex_handles[slot_i];
                    if (h == 0) continue;
                    NvnTexture* tex = bound_texture(h);
                    if (notes_uses && tex && tex->backing) note_use(*tex->backing, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, false);
                    if (tex && tex->is_scene && !sees_light && &sb == &fs_state) {
                        if (!(sb.prog_stage->compiled.tex_slots >> slot_i & 1u)) continue;
                        if (const u32 place = cut_picture(*tex); place != kCutPictures) {
                            CutPicture& cut = cut_pictures[place];
                            if (tex->backing->cut_is_current) {
                                if (cut.made_in != picture_serial) cut.earlier = {tex->backing, tex->width, tex->height, picture_serial};
                                continue;
                            }
                            end_rendering();
                            cut_again(frame_cmd, *tex, cut);
                            continue;
                        }
                    }
                    if (tex && tex->backing && !is_active_rt(tex) &&
                        tex->backing->layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
                        end_rendering();
                        transition_tex(frame_cmd, *tex, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
                    }
                }
            };
            if (tex_layouts_dirty || vs_state.tex_dirty) prep_stage_textures(vs_state);
            if (tex_layouts_dirty || fs_state.tex_dirty) prep_stage_textures(fs_state);
            tex_layouts_dirty = false;

            // Begin Vulkan 1.3 Dynamic Rendering pass if not active
            if (!begin_rendering_if_needed()) return false;

            out_pipe = cached_pipe;
            if (out_pipe != last_pipe) {
                vkCmdBindPipeline(frame_cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, out_pipe);
                last_pipe = out_pipe;
            }

            if (const Place place = place_of_draw(); place != cur_place) {
                if (place == Place::Projected || cur_place == Place::Projected) vs_state.ubo_dirty = true;
                cur_place = place;
                dyn_vp_dirty = dyn_sc_dirty = true;
            }
            if (hud_quality != platform::HudQuality::Original) {
                const bool interface_now = cur_num_streams > 0 && cur_streams[0].stride == kInterfaceVertex && !cur_ds.depth_test();
                if (interface_now != draws_interface) fs_state.tex_dirty = true;
                draws_interface = interface_now;
            }
            if (nvn_config().sharper_textures) {
                const bool solid_now = cur_ds.depth_test() && cur_ds.depth_write() && !(cur_color.blend_enables & 1u);
                if (solid_now != draws_solid) fs_state.tex_dirty = true;
                draws_solid = solid_now;
            }
            if (ambient_occlusion.ready()) {
                // Not for what takes a part of the light that is already there, because it would do so twice
                constexpr u8 kOneMinusAlpha = 6;
                const bool shade_now = has_shade && is_scene_size(cur_ds_tex) && (!(cur_color.blend_enables & 1u) || cur_blends[0].dst_c == kOneMinusAlpha);
                if (shade_now != sees_shade) fs_state.tex_dirty = true;
                sees_shade = shade_now;
            }
            if (const DrawLight light = light_of_draw(); light != cur_light) {
                cur_light = light;
                dyn_pc_dirty = true;
            }
            const float middle = in_the_middle(cur_place) ? cur_scale.middle() : 0.0f;
            if (cur_place == Place::Movie) {  // Nothing else draws at its sides
                const VkClearAttachment black{VK_IMAGE_ASPECT_COLOR_BIT, 0, {}};
                const u32 side = static_cast<u32>(std::lround(middle));
                const VkClearRect sides[] = {{{{0, 0}, {side, cur_scale.height}}, 0, 1},
                                             {{{static_cast<i32>(cur_scale.width - side), 0}, {side, cur_scale.height}}, 0, 1}};
                vkCmdClearAttachments(frame_cmd, 1, &black, 2, sides);
            }

            // Set Vulkan 1.3 dynamic states ONLY when modified!
            if (dyn_all_dirty || dyn_vp_dirty) {
                const float scale = cur_scale.factor();
                const float scale_x = in_the_middle(cur_place) ? scale : static_cast<float>(cur_scale.width) / static_cast<float>(kGameWidth);
                VkViewport vkp{};
                vkp.x = middle + vp_x * scale_x;
                vkp.y = (window_origin_upper_left ? (vp_y + vp_h) : (static_cast<float>(cur_fb_h) - vp_y)) * scale;
                vkp.width = std::max(1.0f, vp_w) * scale_x;
                vkp.height = -std::max(1.0f, vp_h) * scale;
                if (cur_place == Place::Filled) {
                    const float center = static_cast<float>(cur_scale.height) / 2.0f;
                    vkp.y = center + (vkp.y - center) * cur_scale.wider();
                    vkp.height *= cur_scale.wider();
                }
                vkp.minDepth = std::clamp(depth_near, 0.0f, 1.0f);
                vkp.maxDepth = std::clamp(depth_far, 0.0f, 1.0f);
                vkCmdSetViewport(frame_cmd, 0, 1, &vkp);
                vkCmdSetLineWidth(frame_cmd, vk.features().wideLines ? std::clamp(scale, 1.0f, vk.limits().lineWidthRange[1]) : 1.0f);
                dyn_vp_dirty = false;
            }
            if (dyn_all_dirty || dyn_sc_dirty) {
                const i32 sy = window_origin_upper_left ? sc_y : (static_cast<i32>(cur_fb_h) - (sc_y + sc_h));
                const PictureScale scale = in_the_middle(cur_place) ? PictureScale{cur_scale.height * kGameWidth / kGameHeight, cur_scale.height} : cur_scale;
                VkRect2D scr = scaled_rect(scale, std::max(0, sc_x), std::max(0, sy), std::max(0, sc_w - std::max(0, -sc_x)),
                                           std::max(0, sc_h - std::max(0, -sy)));
                scr.offset.x += static_cast<i32>(std::lround(middle));
                scr.extent.width = std::min(scr.extent.width, static_cast<u32>(std::numeric_limits<i32>::max() - scr.offset.x));  // The game may set no limit
                vkCmdSetScissor(frame_cmd, 0, 1, &scr);
                dyn_sc_dirty = false;
            }
            if (dyn_all_dirty || dyn_blend_dirty) {
                vkCmdSetBlendConstants(frame_cmd, blend_const);
                dyn_blend_dirty = false;
            }
            if (dyn_all_dirty || prim_changed) {
                vkCmdSetPrimitiveTopology(frame_cmd, vk_topo);
                last_prim = nvn_prim;
            }
            if (dyn_all_dirty || dyn_poly_dirty) {
                const VkCullModeFlags cull = (cur_poly.cull_face == 1) ? VK_CULL_MODE_FRONT_BIT
                                           : (cur_poly.cull_face == 2) ? VK_CULL_MODE_BACK_BIT
                                           : (cur_poly.cull_face == 3) ? VK_CULL_MODE_FRONT_AND_BACK
                                                                       : VK_CULL_MODE_NONE;
                vkCmdSetCullMode(frame_cmd, cull);
                vkCmdSetFrontFace(frame_cmd, (cur_poly.front_face == 0) ? VK_FRONT_FACE_CLOCKWISE
                                                                        : VK_FRONT_FACE_COUNTER_CLOCKWISE);
                vkCmdSetRasterizerDiscardEnable(frame_cmd, raster_discard ? VK_TRUE : VK_FALSE);
                vkCmdSetDepthBiasEnable(frame_cmd, (cur_poly.offset_enables != 0) ? VK_TRUE : VK_FALSE);
                vkCmdSetDepthBias(frame_cmd, poly_off_units, vk.features().depthBiasClamp ? poly_off_clamp : 0.0f, poly_off_factor);
                dyn_poly_dirty = false;
            }
            if (dyn_all_dirty || dyn_ds_dirty) {
                vkCmdSetDepthTestEnable(frame_cmd, cur_ds.depth_test() ? VK_TRUE : VK_FALSE);
                vkCmdSetDepthWriteEnable(frame_cmd, cur_ds.depth_write() ? VK_TRUE : VK_FALSE);
                vkCmdSetDepthCompareOp(frame_cmd, nvn_compare_to_vk(cur_ds.depth_func()));
                vkCmdSetDepthBoundsTestEnable(frame_cmd, (depth_bounds_en && vk.features().depthBounds) ? VK_TRUE : VK_FALSE);
                vkCmdSetDepthBounds(frame_cmd, depth_bounds_min, depth_bounds_max);
                vkCmdSetStencilTestEnable(frame_cmd, cur_ds.stencil_test() ? VK_TRUE : VK_FALSE);
                vkCmdSetStencilOp(frame_cmd, VK_STENCIL_FACE_FRONT_BIT,
                                  nvn_stencil_op_to_vk(cur_ds.front_fail()),
                                  nvn_stencil_op_to_vk(cur_ds.front_zpass()),
                                  nvn_stencil_op_to_vk(cur_ds.front_zfail()),
                                  nvn_compare_to_vk(cur_ds.front_func()));
                vkCmdSetStencilOp(frame_cmd, VK_STENCIL_FACE_BACK_BIT,
                                  nvn_stencil_op_to_vk(cur_ds.back_fail()),
                                  nvn_stencil_op_to_vk(cur_ds.back_zpass()),
                                  nvn_stencil_op_to_vk(cur_ds.back_zfail()),
                                  nvn_compare_to_vk(cur_ds.back_func()));
                vkCmdSetStencilReference(frame_cmd, VK_STENCIL_FACE_FRONT_BIT, stencil_ref_f);
                vkCmdSetStencilReference(frame_cmd, VK_STENCIL_FACE_BACK_BIT, stencil_ref_b);
                vkCmdSetStencilWriteMask(frame_cmd, VK_STENCIL_FACE_FRONT_BIT, stencil_wmask_f);
                vkCmdSetStencilWriteMask(frame_cmd, VK_STENCIL_FACE_BACK_BIT, stencil_wmask_b);
                vkCmdSetStencilCompareMask(frame_cmd, VK_STENCIL_FACE_FRONT_BIT, stencil_cmask_f);
                vkCmdSetStencilCompareMask(frame_cmd, VK_STENCIL_FACE_BACK_BIT, stencil_cmask_b);
                dyn_ds_dirty = false;
            }
            if (dyn_all_dirty || dyn_pc_dirty) {
                PushValues pc{};
                pc.point_scale = cur_scale.factor();
                pc.alpha_ref = alpha_ref;
                pc.alpha_func = cur_color.alpha_func;
                pc.flags = (depth_zero_to_one ? 0u : kPushDepthMinusOneToOne) | (window_origin_upper_left ? 0u : kPushLowerLeftOrigin) | (is_shifted ? kPushShifted : 0u);
                pc.light = cur_light.times;
                pc.most = cur_light.most;
                vkCmdPushConstants(frame_cmd, pipeline_layout,
                                   VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), &pc);
                dyn_pc_dirty = false;
            }
            dyn_all_dirty = false;

            // Upload & bind per-stage UBO descriptor sets (Set 0 = VS, Set 1 = FS), cached across draws!
            auto build_and_bind_stage_ubos = [&](u32 set_idx, StageBindings& sb) {
                const u32 mask = sb.prog_stage->compiled.cbuf_mask;
                if (mask == 0) return;
                if (!sb.ubo_dirty && !sb.tex_dirty && sb.cached_ds != VK_NULL_HANDLE && sb.cached_mask == mask) {
                    return;  // Already bound with identical UBOs & texture handles!
                }

                VkDescriptorSet ds = VK_NULL_HANDLE;
                auto dsai = vk_init<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
                dsai.descriptorPool = frame_ubo_pool;
                dsai.descriptorSetCount = 1;
                dsai.pSetLayouts = &ubo_set_layouts[set_idx];
                if (vkAllocateDescriptorSets(dev, &dsai, &ds) != VK_SUCCESS) return;
                ++ubo_sets_used;

                std::array<VkDescriptorBufferInfo, 15> bi_arr{};
                std::array<VkWriteDescriptorSet, 15> w_arr{};
                u32 wcnt = 0;

                for (u32 bank = 2; bank <= 16; ++bank) {
                    if (!(mask & (1u << bank))) continue;
                    u64 ring_off = 0;  // default to 64 KiB zeroed dummy block
                    sb.values[bank] = PictureValues::kNone;
                    sb.data[bank] = {};
                    if (bank == 2) {
                        if (sb.tex_dirty || sb.cached_c2_off == 0) {
                            ring_off = ring_alloc(512ULL, 256ULL);
                            std::memset(ring_mapped + ring_off, 0, 512u);
                            std::array<u64, 32> handles = sb.tex_handles;
                            const u32 of_interface = draws_interface && set_idx == 1 ? sb.prog_stage->compiled.tex_slots : 0;
                            const bool solid = draws_solid && set_idx == 1;
                            for (u32 i = 0; i < handles.size(); ++i) {
                                const bool may_be_cut = scene_light && set_idx == 1 && !sees_light && (sb.prog_stage->compiled.tex_slots >> i & 1u);
                                const NvnTexture* tex = bound_texture(handles[i]);
                                const u32 cut = may_be_cut && tex && tex->is_scene ? cut_picture(*tex) : kCutPictures;
                                const u32 large = tex && tex != bound_tex_slots[handle_tex_slot(handles[i])] ? place_of_large(*tex) : 0;
                                handles[i] = shown_handle(handles[i], (of_interface >> i & 1) != 0, solid);
                                if (large != 0) handles[i] = (handles[i] & ~u64{kMaxBindlessTextures - 1u}) | large;
                                if (cut != kCutPictures) handles[i] = (handles[i] & ~u64{kMaxBindlessTextures - 1u}) | (kFirstCutPicture + cut);
                                if (light_from == 0 || set_idx != 1 || !(sb.prog_stage->compiled.tex_slots >> i & 1u) || !handles[i]) continue;
                                if (tex && tex->backing.get() == light_copy) handles[i] = (handles[i] & ~u64{kMaxBindlessTextures - 1u}) | light_from;
                            }
                            if (reads_result && set_idx == 1) handles[0] = (handles[0] & ~u64{kMaxBindlessTextures - 1u}) | kUpscaledPlace;
                            std::memcpy(ring_mapped + ring_off + 0x20u, handles.data(), sizeof handles);
                            if (sees_shade && set_idx == 1) {
                                const float part = 1.0f / static_cast<float>(ambient_occlusion.pixels());
                                std::memcpy(ring_mapped + ring_off + kShadeWord * 4u, &kShadePlace, 4);
                                std::memcpy(ring_mapped + ring_off + kShadePartWord * 4u, &part, 4);
                            }
                            sb.cached_c2_off = ring_off;
                            sb.tex_dirty = false;
                        } else {
                            ring_off = sb.cached_c2_off;
                        }
                    } else {
                        const auto& u = sb.ubos[bank - 3];
                        const u8* hptr = nullptr;
                        u64 avail = 0;
                        if (u.gpu_addr && u.size && resolve_gpu_addr(u.gpu_addr, hptr, avail)) {
                            const u64 cpy = std::min<u64>({u.size, avail, 65536ULL});
                            constexpr u32 kInterfaceProjection = 15;
                            if (cur_place == Place::Projected && set_idx == 0 && bank == kInterfaceProjection && cpy >= 5 * 16) {
                                ring_off = ring_alloc(cpy, 256ULL);
                                std::memcpy(ring_mapped + ring_off, hptr, cpy);
                                float across[4], shift;  // The row of the matrix for x, and what is added to it after the matrix
                                std::memcpy(across, hptr, sizeof(across));
                                std::memcpy(&shift, hptr + 4 * 16, sizeof(shift));
                                for (float& value : across) value /= cur_scale.wider();
                                shift /= cur_scale.wider();
                                std::memcpy(ring_mapped + ring_off, across, sizeof(across));
                                std::memcpy(ring_mapped + ring_off + 4 * 16, &shift, sizeof(shift));
                            } else {
                                ring_off = ring_upload_cached(u.gpu_addr, hptr, cpy, 256ULL);
                                // The interface would come apart, because its parts are not drawn alike. The last bank is also
                                // where the bones of the picture before are, for the blur of what moves.
                                const bool stay = bank >= kInterfaceProjection && (set_idx == 1 || (mask >> kInterfaceProjection & 1u));
                                if (values) sb.values[bank] = values->add_values(ring_off, hptr, static_cast<u32>(cpy), stay);
                                sb.data[bank] = {ring_off, cpy, hptr};
                            }
                        }
                    }
                    bi_arr[wcnt] = {ring_buf, ring_off, 65536ULL};
                    w_arr[wcnt].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                    w_arr[wcnt].dstSet = ds;
                    w_arr[wcnt].dstBinding = bank;
                    w_arr[wcnt].descriptorCount = 1;
                    w_arr[wcnt].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
                    w_arr[wcnt].pBufferInfo = &bi_arr[wcnt];
                    ++wcnt;
                }
                if (wcnt > 0) vkUpdateDescriptorSets(dev, wcnt, w_arr.data(), 0, nullptr);
                vkCmdBindDescriptorSets(frame_cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout,
                                        set_idx, 1, &ds, 0, nullptr);
                sb.ubo_dirty = false;
                sb.cached_mask = mask;
                sb.cached_ds = ds;
            };

            const auto t_d0 = SteadyClock::now();
            build_and_bind_stage_ubos(0, vs_state);
            build_and_bind_stage_ubos(1, fs_state);
            if (draws_motion) bind_values_before();
            prof_desc_ms += std::chrono::duration<double, std::milli>(SteadyClock::now() - t_d0).count();

            // Bind active vertex buffers
            u32 used_streams = 0;
            for (u32 i = 0; i < cur_num_attribs; ++i) {
                if (cur_attribs[i].valid()) used_streams |= (1u << cur_attribs[i].stream());
            }
            for (u32 s = 0; s < 16; ++s) {
                if (!(used_streams & (1u << s))) continue;
                VkBuffer vb = ring_buf;
                VkDeviceSize vboff = 0;
                const auto& b = vbs[s];
                const u8* hptr = nullptr;
                u64 avail = 0;
                NvnMemPool* pool = nullptr;
                u64 poff = 0;
                if (b.gpu_addr && resolve_gpu_addr(b.gpu_addr, hptr, avail, &pool, &poff)) {
                    const u64 sz = (b.size > 0) ? std::min(b.size, avail) : std::min<u64>(avail, 65536ULL);
                    const VkBuffer pool_buf = (sz > 32ULL * 1024ULL && pool) ? imported_pool_buffer(*pool) : VK_NULL_HANDLE;
                    if (pool_buf != VK_NULL_HANDLE) {
                        vb = pool_buf;
                        vboff = poff;
                    } else {
                        vboff = ring_upload_cached(b.gpu_addr, hptr, sz, 16ULL);
                    }
                }
                vkCmdBindVertexBuffers(frame_cmd, s, 1, &vb, &vboff);
            }
            const MissingInputs missing = find_missing_inputs(vs_state.prog_stage->compiled.input_attr_mask, cur_num_attribs, [&](u32 i) { return cur_attribs[i]; });
            if (missing.locations) {
                const VkDeviceSize zero = 0;
                vkCmdBindVertexBuffers(frame_cmd, missing.binding, 1, &ring_buf, &zero);
            }
            return true;
        };

        // The same over `light_picture`, from where the light still is
        const auto draw_with_light = [&](u32 nvn_prim, const auto& draw) {
            if (!light_goes_on) return;
            NvnTexture* const to = cur_rts[0];
            NvnTexture* const depth = cur_ds_tex;
            const VkImageView view = cur_rt_views[0];
            const auto draw_to = [&](NvnTexture* picture, VkImageView its_view, NvnTexture* its_depth) {
                end_rendering();
                cur_rts[0] = picture;
                cur_rt_views[0] = its_view;
                cur_ds_tex = its_depth;
                pipe_dirty = tex_layouts_dirty = true;
            };
            draw_to(&light_picture, light_picture.attach_view, nullptr);
            VkPipeline pipe = VK_NULL_HANDLE;
            const bool drawn = prepare_draw(nvn_prim, pipe) && light_from != 0;
            if (drawn) draw();
            draw_to(to, view, depth);
            // So that the next draw over any of them waits for this one, and `changes` goes up with it
            for (NvnTexture* drawn_to : {to, &light_picture}) transition_tex(frame_cmd, *drawn_to, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            if (drawn) set_light_behind(*to->backing, light_picture.backing);
            light_goes_on = false;
        };

        // For the presenter to find the same draw in the next picture
        const auto note_draw = [&](u64 mesh, u32 count) {
            if (!values) return;
            const NvnProgramStage &vs = *vs_state.prog_stage, &fs = *fs_state.prog_stage;
            u64 kind = 0;
            for (const u64 v : {vs.shader_hash, fs.shader_hash, cur_num_rts && cur_rts[0] ? u64{static_cast<u32>(cur_rts[0]->vk_format)} << 32 | cur_num_rts : u64{0},
                                u64{cur_fb_w} << 32 | cur_fb_h << 8 | (cur_ds_tex ? 1u : 0u), static_cast<u64>(static_cast<i64>(vp_x) * 65536 + static_cast<i64>(vp_y)),
                                static_cast<u64>(static_cast<i64>(vp_w)), u64{count}}) {
                kind = (kind ^ (v + 0x9E3779B97F4A7C15ULL + (kind << 6) + (kind >> 2))) * 0xBF58476D1CE4E5B9ULL;
            }
            PictureValues::Bound bound;
            for (u32 bank = 3; bank < PictureValues::kBanks; ++bank) {
                if (vs.compiled.cbuf_mask >> bank & 1u) bound.bank[0][bank] = vs_state.values[bank];
                if (fs.compiled.cbuf_mask >> bank & 1u) bound.bank[1][bank] = fs_state.values[bank];
            }
            values->add_draw(kind, mesh, count <= 6, bound, vs.compiled.cbuf_reads, fs.compiled.cbuf_reads);
        };

        // Between the depth of the 3D scene and its colors, the game turns that depth into its own units, in a picture of the same size
        const auto shade_scene = [&] {
            if ((!ambient_occlusion.ready() && !in_scene) || cur_num_rts != 1 || cur_rts[0]->vk_format != VK_FORMAT_R32_SFLOAT || !is_scene_size(cur_rts[0])) return;
            if (fs_state.prog_stage->compiled.tex_slots != 1u || !fs_state.tex_handles[0]) return;
            NvnTexture* depth = bound_texture(fs_state.tex_handles[0]);
            if (!is_scene_size(depth) || !depth->is_depth || depth->backing->layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) return;
            constexpr u32 kCameraBank = 4;
            const auto& camera = fs_state.ubos[kCameraBank - 3];
            const u8* hptr = nullptr;
            u64 avail = 0;
            if (!camera.gpu_addr || !resolve_gpu_addr(camera.gpu_addr, hptr, avail)) return;
            const u64 size = std::min<u64>({camera.size, avail, 65536ULL});
            // The same place that the draw had them in, where the presenter changes them for the pictures between two
            const u64 place = ring_upload_cached(camera.gpu_addr, hptr, size, 256ULL);
            if (in_scene && size >= SceneUpscaler::kCameraSize) {
                float range[2], up;  // The nearest that is seen and how far it goes from there, and the projection from bottom to top
                std::memcpy(range, hptr + 28 * 16, sizeof(range));
                std::memcpy(&up, hptr + 5 * 16 + 4, sizeof(up));
                const u32 group = values ? values->add_values(place, hptr, static_cast<u32>(size), false) : PictureValues::kNone;
                if (values) values->add_reads(group, SceneUpscaler::kCameraRows);
                scene.emplace();
                scene_depth = depth;
                scene->camera = place;
                scene->camera_before = place_before(group, {place, size, hptr});
                scene->near_plane = range[0];
                scene->far_plane = range[0] + range[1];
                scene->field_of_view = 2 * std::atan(1 / up);
            }
            if (!ambient_occlusion.ready() || size < AmbientOcclusion::kCameraSize) return;
            end_rendering();
            has_shade = ambient_occlusion.make(frame_cmd, depth->sample_view, place);
            dyn_pc_dirty = true;
        };

        // Replay all submitted command handles in order
        for (u32 hi = 0; hi < num_handles; ++hi) {
            auto hit = submitted_handles.find(handles[hi]);
            if (hit == submitted_handles.end()) continue;
            const auto& clist = hit->second;
            for (const auto& c : clist.cmds) {
                switch (c.kind) {
                    case CmdKind::SetRenderTargets: {
                        end_rendering();
                        pipe_dirty = true;
                        tex_layouts_dirty = true;
                        dyn_vp_dirty = true;
                        dyn_sc_dirty = true;
                        const auto& rp = clist.rt_payloads[c.extra];
                        cur_num_rts = std::min(c.u0, 8u);
                        cur_fb_w = 0;
                        cur_fb_h = 0;
                        for (u32 i = 0; i < cur_num_rts; ++i) {
                            auto it = textures.find(rp.rt_tex[i]);
                            if (it != textures.end() && it->second.image) {
                                cur_rts[i] = &it->second;
                                cur_rt_views[i] = rp.rt_has_view[i]
                                                      ? create_custom_view(it->second, &rp.rt_views[i], false)
                                                      : it->second.attach_view;
                                const u32 mip = rp.rt_has_view[i] && (rp.rt_views[i].flags & 1u)
                                                    ? std::min(rp.rt_views[i].min_level, it->second.levels - 1u)
                                                    : 0u;
                                const u32 lay = rp.rt_has_view[i] && (rp.rt_views[i].flags & 2u)
                                                    ? std::min(rp.rt_views[i].min_layer, it->second.array_layers - 1u)
                                                    : 0u;
                                cur_rt_mip[i] = mip;
                                cur_rt_layer[i] = lay;
                                cur_fb_w = std::max(1u, it->second.width >> mip);
                                cur_fb_h = std::max(1u, it->second.height >> mip);
                            } else {
                                cur_rts[i] = nullptr;
                                cur_rt_views[i] = VK_NULL_HANDLE;
                                cur_rt_mip[i] = 0;
                                cur_rt_layer[i] = 0;
                            }
                        }
                        if (rp.ds_tex) {
                            auto dit = textures.find(rp.ds_tex);
                            if (dit != textures.end() && dit->second.image) {
                                cur_ds_tex = &dit->second;
                                cur_ds_view = rp.ds_has_view
                                                  ? create_custom_view(dit->second, &rp.ds_view, false)
                                                  : dit->second.attach_view;
                                if (cur_fb_w == 0) {
                                    cur_fb_w = dit->second.width;
                                    cur_fb_h = dit->second.height;
                                }
                            } else {
                                cur_ds_tex = nullptr;
                                cur_ds_view = VK_NULL_HANDLE;
                            }
                        } else {
                            cur_ds_tex = nullptr;
                            cur_ds_view = VK_NULL_HANDLE;
                        }
                        if (cur_fb_w == 0) { cur_fb_w = kGameWidth; cur_fb_h = kGameHeight; }
                        targets = &rp;
                        if (scene_scale != screen_scale) {
                            const NvnTexture* first = cur_num_rts != 0 ? cur_rts[0] : cur_ds_tex;
                            draw_in_size(first && (first->backing->is_large_now || (cur_num_rts != 0 && cur_fb_w == kGameWidth && first->backing->scale == screen_scale)));
                        }
                        find_scale();
                        break;
                    }
                    case CmdKind::BindProgram: {
                        auto pit = programs.find(c.a0);
                        if (pit != programs.end()) {
                            for (auto& st : pit->second.stages) {
                                if (st.stage == MaxwellStage::Vertex && (c.u0 & 1u)) {
                                    if (vs_state.prog_stage != &st) { vs_state.prog_stage = &st; pipe_dirty = true; vs_state.tex_dirty = true; }
                                }
                                if (st.stage == MaxwellStage::Fragment && (c.u0 & 2u)) {
                                    if (fs_state.prog_stage != &st) { fs_state.prog_stage = &st; pipe_dirty = true; fs_state.tex_dirty = true; }
                                }
                            }
                        }
                        break;
                    }
                    case CmdKind::BindUniformBuffer: {
                        // NVNshaderStage: 0 = VERTEX, 1 = FRAGMENT
                        if (c.u1 < 14) {
                            if (c.u0 == 0) {
                                if (vs_state.ubos[c.u1].gpu_addr != c.a0 || vs_state.ubos[c.u1].size != c.a1) {
                                    vs_state.ubos[c.u1] = {c.a0, c.a1};
                                    vs_state.ubo_dirty = true;
                                }
                            } else if (c.u0 == 1) {
                                if (fs_state.ubos[c.u1].gpu_addr != c.a0 || fs_state.ubos[c.u1].size != c.a1) {
                                    fs_state.ubos[c.u1] = {c.a0, c.a1};
                                    fs_state.ubo_dirty = true;
                                }
                            }
                        }
                        break;
                    }
                    case CmdKind::BindTexture: {
                        if (c.u1 < 32) {
                            if (c.u0 == 0) {
                                if (vs_state.tex_handles[c.u1] != c.a0) {
                                    vs_state.tex_handles[c.u1] = c.a0;
                                    vs_state.tex_dirty = true;
                                }
                            } else if (c.u0 == 1) {
                                if (fs_state.tex_handles[c.u1] != c.a0) {
                                    fs_state.tex_handles[c.u1] = c.a0;
                                    fs_state.tex_dirty = true;
                                }
                            }
                        }
                        break;
                    }
                    case CmdKind::BindVertexBuffer: {
                        if (c.u0 < 16) vbs[c.u0] = {c.a0, c.a1};
                        break;
                    }
                    case CmdKind::BindVertexAttribState: {
                        cur_num_attribs = std::min(c.u1, 16u);
                        if (cur_num_attribs > 0) {
                            std::memcpy(cur_attribs.data(), clist.vas_pool.data() + c.u0, cur_num_attribs * sizeof(PackedVertexAttrib));
                        }
                        pipe_dirty = true;
                        break;
                    }
                    case CmdKind::BindVertexStreamState: {
                        cur_num_streams = std::min(c.u1, 16u);
                        if (cur_num_streams > 0) {
                            std::memcpy(cur_streams.data(), clist.vss_pool.data() + c.u0, cur_num_streams * sizeof(PackedVertexStream));
                        }
                        pipe_dirty = true;
                        break;
                    }
                    case CmdKind::BindBlendState: {
                        PackedBlendState bs{};
                        std::memcpy(&bs, &c.a0, 8);
                        if (bs.target < 8) { cur_blends[bs.target] = bs; pipe_dirty = true; }
                        break;
                    }
                    case CmdKind::BindColorState: {
                        std::memcpy(&cur_color, &c.u0, 4);
                        pipe_dirty = true;
                        dyn_pc_dirty = true;
                        break;
                    }
                    case CmdKind::BindChannelMaskState: {
                        std::memcpy(&cur_cmask, &c.u0, 4);
                        pipe_dirty = true;
                        break;
                    }
                    case CmdKind::BindDepthStencilState: {
                        std::memcpy(&cur_ds, &c.a0, 8);
                        dyn_ds_dirty = true;
                        break;
                    }
                    case CmdKind::BindPolygonState: {
                        const u8 old_mode = cur_poly.polygon_mode;
                        std::memcpy(&cur_poly, &c.u0, 4);
                        if (cur_poly.polygon_mode != old_mode) pipe_dirty = true;
                        dyn_poly_dirty = true;
                        break;
                    }
                    case CmdKind::BindMultisampleState: {
                        cur_ms.samples = c.u0; cur_ms.ms_enable = c.u1; cur_ms.a2c_enable = c.u2;
                        break;
                    }
                    case CmdKind::SetViewport:
                        vp_x = c.f[0]; vp_y = c.f[1]; vp_w = c.f[2]; vp_h = c.f[3];
                        dyn_vp_dirty = true;
                        break;
                    case CmdKind::SetScissor:
                        sc_x = c.i[0]; sc_y = c.i[1]; sc_w = c.i[2]; sc_h = c.i[3];
                        dyn_sc_dirty = true;
                        break;
                    case CmdKind::SetDepthRange:
                        depth_near = c.f[0]; depth_far = c.f[1];
                        dyn_vp_dirty = true;
                        break;
                    case CmdKind::SetDepthBounds:
                        depth_bounds_en = (c.u0 != 0); depth_bounds_min = c.f[0]; depth_bounds_max = c.f[1];
                        dyn_ds_dirty = true;
                        break;
                    case CmdKind::SetBlendColor:
                        std::memcpy(blend_const, c.f, 16);
                        dyn_blend_dirty = true;
                        break;
                    case CmdKind::SetAlphaRef:
                        alpha_ref = c.f[0];
                        dyn_pc_dirty = true;
                        break;
                    case CmdKind::SetStencilRef:
                        if (c.u0 & 1u) stencil_ref_f = c.u1;
                        if (c.u0 & 2u) stencil_ref_b = c.u1;
                        dyn_ds_dirty = true;
                        break;
                    case CmdKind::SetStencilMask:
                        if (c.u0 & 1u) stencil_wmask_f = c.u1;
                        if (c.u0 & 2u) stencil_wmask_b = c.u1;
                        dyn_ds_dirty = true;
                        break;
                    case CmdKind::SetStencilValueMask:
                        if (c.u0 & 1u) stencil_cmask_f = c.u1;
                        if (c.u0 & 2u) stencil_cmask_b = c.u1;
                        dyn_ds_dirty = true;
                        break;
                    case CmdKind::SetPolygonOffsetClamp:
                        poly_off_factor = c.f[0]; poly_off_units = c.f[1]; poly_off_clamp = c.f[2];
                        dyn_poly_dirty = true;
                        break;
                    case CmdKind::SetRasterizerDiscard:
                        raster_discard = (c.u0 != 0);
                        dyn_poly_dirty = true;
                        break;
                    case CmdKind::SetDepthClamp:
                        if (depth_clamp != (c.u0 != 0)) {
                            depth_clamp = (c.u0 != 0);
                            pipe_dirty = true;
                        }
                        break;
                    case CmdKind::ResetCounter:
                        if (c.u0 != kNvnCounterSamplesPassed) {
                            warn_unsupported_counter(c.u0);
                            break;
                        }
                        if (query_next + 1u >= kMaxOcclusionQueries) flush_mid_submit();
                        end_rendering();
                        if (counting_samples) end_sample_query();
                        counting_samples = true;
                        counter_base = 0;
                        counter_first_query = query_next;
                        begin_sample_query();
                        break;
                    case CmdKind::ReportCounter: {
                        if (c.u0 != kNvnCounterSamplesPassed || !counting_samples) {
                            warn_unsupported_counter(c.u0);
                            break;
                        }
                        if (query_next + 1u >= kMaxOcclusionQueries) flush_mid_submit();
                        end_rendering();
                        end_sample_query();
                        const u8* hptr = nullptr;
                        u64 avail = 0;
                        if (resolve_gpu_addr(c.a0, hptr, avail) && avail >= kNvnCounterReportSize) {
                            slot.pending_counters.push_back({static_cast<u64>(hptr - g_mem_base), counter_base,
                                                             counter_first_query, query_next - counter_first_query});
                        }
                        begin_sample_query();  // the counter keeps running until the next reset
                        break;
                    }
                    case CmdKind::ClearTexture: {
                        end_rendering();
                        tex_layouts_dirty = true;
                        auto it = textures.find(c.a0);
                        if (it != textures.end() && it->second.image && !it->second.is_depth && !it->second.is_stencil) {
                            change_size(frame_cmd, it->second, false, false);
                            before_clear(it->second);
                            transition_tex(frame_cmd, it->second, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, true);
                            it->second.backing->is_gpu_written = true;
                            VkClearColorValue cv{};
                            std::memcpy(cv.float32, c.f, 16);
                            VkImageSubresourceRange rng{VK_IMAGE_ASPECT_COLOR_BIT, 0, it->second.levels, 0, it->second.array_layers};
                            if (c.extra != 0xFFFFFFFFu) {
                                const auto& cp = clist.copy_payloads[c.extra];
                                if (cp.has_v0 && (cp.v0.flags & 1u)) {
                                    rng.baseMipLevel = std::min(cp.v0.min_level, it->second.levels - 1u);
                                    rng.levelCount = cp.v0.num_levels ? std::min(cp.v0.num_levels, it->second.levels - rng.baseMipLevel) : 1u;
                                }
                                if (cp.has_v0 && (cp.v0.flags & 2u)) {
                                    rng.baseArrayLayer = std::min(cp.v0.min_layer, it->second.array_layers - 1u);
                                    rng.layerCount = cp.v0.num_layers ? std::min(cp.v0.num_layers, it->second.array_layers - rng.baseArrayLayer) : 1u;
                                }
                            }
                            vkCmdClearColorImage(frame_cmd, it->second.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &cv, 1, &rng);
                            transition_tex(frame_cmd, it->second, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
                        }
                        break;
                    }
                    case CmdKind::ClearColor: {
                        tex_layouts_dirty = true;
                        if (c.u0 < cur_num_rts && cur_rts[c.u0] && cur_rts[c.u0]->image) {
                            before_clear(*cur_rts[c.u0]);
                            const i32 sy = window_origin_upper_left ? sc_y : (static_cast<i32>(cur_fb_h) - (sc_y + sc_h));
                            const i32 cx = std::max(0, sc_x);
                            const i32 cy = std::max(0, sy);
                            const i32 cw = std::min(static_cast<i32>(cur_fb_w) - cx, std::max(0, sc_w - std::max(0, -sc_x)));
                            const i32 ch = std::min(static_cast<i32>(cur_fb_h) - cy, std::max(0, sc_h - std::max(0, -sy)));
                            if (cw > 0 && ch > 0) {
                                const bool full_rect = (cx == 0 && cy == 0 &&
                                                        cw >= static_cast<i32>(cur_fb_w) && ch >= static_cast<i32>(cur_fb_h));
                                if (full_rect) {
                                    end_rendering();
                                    if (scene_scale != screen_scale && cur_rts[c.u0]->backing->scale == screen_scale && !is_window_picture(*cur_rts[c.u0]) && cur_fb_w == kGameWidth) {
                                        draw_in_size(false);
                                        find_scale();
                                    }
                                    transition_tex(frame_cmd, *cur_rts[c.u0], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, true);
                                    cur_rts[c.u0]->backing->is_gpu_written = true;
                                    VkClearColorValue cv{};
                                    std::memcpy(cv.float32, c.f, 16);
                                    VkImageSubresourceRange rng{VK_IMAGE_ASPECT_COLOR_BIT, cur_rt_mip[c.u0], 1, cur_rt_layer[c.u0], 1};
                                    vkCmdClearColorImage(frame_cmd, cur_rts[c.u0]->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &cv, 1, &rng);
                                } else if (begin_rendering_if_needed()) {
                                    VkClearAttachment ca{};
                                    ca.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                                    ca.colorAttachment = c.u0;
                                    std::memcpy(ca.clearValue.color.float32, c.f, 16);
                                    VkClearRect cr{};
                                    cr.rect = scaled_rect(cur_scale, cx, cy, cw, ch);
                                    cr.baseArrayLayer = 0;
                                    cr.layerCount = 1;
                                    vkCmdClearAttachments(frame_cmd, 1, &ca, 1, &cr);
                                }
                            }
                        }
                        break;
                    }
                    case CmdKind::ClearDepthStencil: {
                        end_rendering();
                        tex_layouts_dirty = true;
                        if (cur_ds_tex && cur_num_rts == 0 && scene_scale != screen_scale) {
                            draw_in_size(false);
                            find_scale();
                        }
                        if (cur_ds_tex && cur_ds_tex->image && (cur_ds_tex->is_depth || cur_ds_tex->is_stencil)) {
                            const bool whole = (!cur_ds_tex->is_depth || c.u0) && (!cur_ds_tex->is_stencil || c.u2);
                            if (notes_uses && !whole) note_use(*cur_ds_tex->backing, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, false);
                            transition_tex(frame_cmd, *cur_ds_tex, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, true);
                            cur_ds_tex->backing->is_gpu_written = true;
                            VkClearDepthStencilValue dsv{c.f[0], c.u1};
                            VkImageAspectFlags asp = 0;
                            if (cur_ds_tex->is_depth && c.u0) asp |= VK_IMAGE_ASPECT_DEPTH_BIT;
                            if (is_scene_size(cur_ds_tex)) has_shade = false;
                            if (is_scene_size(cur_ds_tex) && (asp & VK_IMAGE_ASPECT_DEPTH_BIT)) has_motion = false;
                            if (cur_ds_tex->is_stencil && c.u2) asp |= VK_IMAGE_ASPECT_STENCIL_BIT;
                            if (asp != 0) {
                                VkImageSubresourceRange rng{asp, 0, cur_ds_tex->levels, 0, cur_ds_tex->array_layers};
                                vkCmdClearDepthStencilImage(frame_cmd, cur_ds_tex->image,
                                                            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &dsv, 1, &rng);
                            }
                        }
                        break;
                    }
                    case CmdKind::CopyTextureToTexture:
                    case CmdKind::Downsample: {
                        end_rendering();
                        tex_layouts_dirty = true;
                        auto sit = textures.find(c.a0);
                        auto dit = textures.find(c.a1);
                        if (sit != textures.end() && dit != textures.end() && sit->second.image && dit->second.image) {
                            NvnTexture& src = current(sit->second);
                            CopyPayload empty_cp{};
                            const CopyPayload& cp = (c.extra != 0xFFFFFFFFu) ? clist.copy_payloads[c.extra] : empty_cp;
                            const u32 smip = (cp.has_v0 && (cp.v0.flags & 1u)) ? cp.v0.min_level : 0u;
                            const u32 dmip = (cp.has_v1 && (cp.v1.flags & 1u)) ? cp.v1.min_level : 0u;
                            const u32 slay = (cp.has_v0 && (cp.v0.flags & 2u)) ? cp.v0.min_layer : 0u;
                            const u32 dlay = (cp.has_v1 && (cp.v1.flags & 2u)) ? cp.v1.min_layer : 0u;
                            const i32 sw = cp.r0.valid ? cp.r0.w : static_cast<i32>(std::max(1u, src.width >> smip));
                            const i32 sh = cp.r0.valid ? cp.r0.h : static_cast<i32>(std::max(1u, src.height >> smip));
                            const i32 dw = cp.r1.valid ? cp.r1.w : static_cast<i32>(std::max(1u, dit->second.width >> dmip));
                            const i32 dh = cp.r1.valid ? cp.r1.h : static_cast<i32>(std::max(1u, dit->second.height >> dmip));
                            const bool whole = cp.r1.x == 0 && cp.r1.y == 0 && dw == static_cast<i32>(dit->second.width) && dh == static_cast<i32>(dit->second.height);
                            if (has_two_sizes(dit->second)) {
                                const bool large = src.width == kGameWidth && src.backing->scale == screen_scale;
                                if (whole || large) change_size(frame_cmd, dit->second, large, !whole);
                            }
                            NvnTexture& dst = current(dit->second);

                            // Skip Tegra in-place decompression self-copies on aliased VkImage backings!
                            if (src.backing == dst.backing && smip == dmip && slay == dlay &&
                                cp.r0.x == cp.r1.x && cp.r0.y == cp.r1.y && sw == dw && sh == dh) {
                                transition_tex(frame_cmd, dst, dst.backing->layout, true);
                                break;
                            }

                            transition_tex(frame_cmd, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
                            if (notes_uses && !whole) note_use(*dst.backing, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, false);
                            transition_tex(frame_cmd, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, true);
                            dst.backing->is_gpu_written = true;
                            dst.backing->is_finished = src.is_scene ? src.backing->is_finished : src.more_light;

                            const VkRect2D from = scaled_rect(src.backing->scale, cp.r0.x, cp.r0.y, sw, sh);
                            const VkRect2D to = scaled_rect(dst.backing->scale, cp.r1.x, cp.r1.y, dw, dh);
                            const bool same_scale = src.backing->scale == dst.backing->scale;
                            const bool has_depth = src.is_depth || dst.is_depth || src.is_stencil || dst.is_stencil;
                            const auto copy = [&](VkExtent2D size) {
                                VkImageCopy cp_img{};
                                cp_img.srcSubresource = {tex_aspect(src), smip, slay, 1};
                                cp_img.srcOffset = {from.offset.x, from.offset.y, 0};
                                cp_img.dstSubresource = {tex_aspect(dst), dmip, dlay, 1};
                                cp_img.dstOffset = {to.offset.x, to.offset.y, 0};
                                cp_img.extent = {size.width, size.height, 1};
                                vkCmdCopyImage(frame_cmd, src.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                               dst.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &cp_img);
                            };
                            if (src.vk_format == dst.vk_format && sw == dw && sh == dh && sw > 0 && sh > 0 && same_scale) {
                                copy(from.extent);
                            } else if (!has_depth || (src.vk_format == dst.vk_format && !same_scale)) {
                                VkImageBlit bl{};
                                bl.srcSubresource = {tex_aspect(src), smip, slay, 1};
                                bl.srcOffsets[0] = {from.offset.x, from.offset.y, 0};
                                bl.srcOffsets[1] = {from.offset.x + static_cast<i32>(from.extent.width), from.offset.y + static_cast<i32>(from.extent.height), 1};
                                bl.dstSubresource = {tex_aspect(dst), dmip, dlay, 1};
                                bl.dstOffsets[0] = {to.offset.x, to.offset.y, 0};
                                bl.dstOffsets[1] = {to.offset.x + static_cast<i32>(to.extent.width), to.offset.y + static_cast<i32>(to.extent.height), 1};
                                const VkFilter filt = (((c.u0 & 1u) || !same_scale) && !has_depth && src.vk_format != VK_FORMAT_R32_SFLOAT &&
                                                       dst.vk_format != VK_FORMAT_R32_SFLOAT)
                                                          ? VK_FILTER_LINEAR
                                                          : VK_FILTER_NEAREST;
                                vkCmdBlitImage(frame_cmd, src.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                               dst.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                               1, &bl, filt);
                            } else if (src.vk_format == dst.vk_format) {
                                copy({std::min(from.extent.width, to.extent.width), std::min(from.extent.height, to.extent.height)});
                            }

                            if (hdr && !scene_light && !dst.more_light && is_screen_picture(src) && is_screen_picture(dst) && same_scale &&
                                from.offset.x == 0 && from.offset.y == 0 && to.offset.x == 0 && to.offset.y == 0 && sw == dw && sh == dh &&
                                sw == static_cast<i32>(src.width) && sh == static_cast<i32>(src.height)) {
                                if (const auto light = src.more_light ? src.backing : light_behind(src)) {
                                    if (is_held_copy(*dst.backing) && light != held_picture.backing && has_held_picture(src)) {
                                        keep_light(frame_cmd, light, held_picture);
                                        set_light_behind(*dst.backing, held_picture.backing);
                                    } else {
                                        set_light_behind(*dst.backing, light);
                                        last_copy = &dst;
                                    }
                                }
                            }

                            // Zero-stall async GPU->CPU readback for linear CPU-mapped targets (exposure 32x32, depth R32F)!
                            if (dst.cpu_va != 0 && is_linear_tex(dst.flags, dst.stride, dst.has_packaged) &&
                                !dst.is_depth && !dst.is_stencil && slot.readback_buf != VK_NULL_HANDLE) {
                                const auto dfi = nvn_format_info(dst.nvn_format);
                                const u32 bpp = std::max(1u, dfi.bytes_per_block);
                                const u64 copy_bytes = static_cast<u64>(dst.width) * dst.height * bpp;
                                const u64 aligned_off = (slot.readback_cursor + 15ULL) & ~15ULL;
                                if (copy_bytes > 0 && aligned_off + copy_bytes <= kReadbackBufSize) {
                                    transition_tex(frame_cmd, dst, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
                                    VkBufferImageCopy bic{};
                                    bic.bufferOffset = aligned_off;
                                    bic.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, dmip, dlay, 1};
                                    bic.imageExtent = {dst.width, dst.height, 1};
                                    vkCmdCopyImageToBuffer(frame_cmd, dst.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                                           slot.readback_buf, 1, &bic);
                                    make_copies_host_visible(frame_cmd);
                                    slot.pending_readbacks.push_back(
                                        {aligned_off, dst.cpu_va, dst.width, dst.height, bpp, dst.stride});
                                    slot.readback_cursor = aligned_off + copy_bytes;
                                }
                            }
                            // Transition dst immediately to SHADER_READ_ONLY_OPTIMAL so subsequent draws see fresh data!
                            transition_tex(frame_cmd, dst, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
                        }
                        break;
                    }
                    case CmdKind::Barrier: {
                        if (!rendering_active) {
                            auto mb = vk_init<VkMemoryBarrier2>(VK_STRUCTURE_TYPE_MEMORY_BARRIER_2);
                            mb.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
                            mb.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
                            mb.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
                            mb.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
                            auto dep = vk_init<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
                            dep.memoryBarrierCount = 1;
                            dep.pMemoryBarriers = &mb;
                            vkCmdPipelineBarrier2(frame_cmd, &dep);
                        }
                        break;
                    }
                    case CmdKind::DrawArrays: {
                        VkPipeline pipe = VK_NULL_HANDLE;
                        if (prepare_draw(c.u0, pipe)) {
                            const auto draw = [&] { vkCmdDraw(frame_cmd, c.u2, 1, c.u1, 0); };
                            draw();
                            draw_not_under_black(draw);
                            note_draw(c.u1, c.u2);
                            draw_with_light(c.u0, draw);
                            shade_scene();
                            draw_count.fetch_add(1, std::memory_order_relaxed);
                        }
                        break;
                    }
                    case CmdKind::DrawElementsBaseVertex: {
                        VkPipeline pipe = VK_NULL_HANDLE;
                        if (prepare_draw(c.u0, pipe) && c.u2 > 0) {
                            const VkIndexType itype = (c.u1 == 2u) ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16;
                            const u64 elem_sz = (itype == VK_INDEX_TYPE_UINT32) ? 4ULL : 2ULL;
                            const u64 ib_bytes = static_cast<u64>(c.u2) * elem_sz;
                            const u8* hptr = nullptr;
                            u64 avail = 0;
                            NvnMemPool* ipool = nullptr;
                            u64 ipoff = 0;
                            if (resolve_gpu_addr(c.a0, hptr, avail, &ipool, &ipoff)) {
                                const u64 cpy = std::min(ib_bytes, avail);
                                const VkBuffer pool_buf = (ib_bytes > 32ULL * 1024ULL && ipool) ? imported_pool_buffer(*ipool) : VK_NULL_HANDLE;
                                const auto bind_indices = [&] {
                                    if (pool_buf != VK_NULL_HANDLE) vkCmdBindIndexBuffer(frame_cmd, pool_buf, ipoff, itype);
                                    else vkCmdBindIndexBuffer(frame_cmd, ring_buf, ring_upload_cached(c.a0, hptr, cpy, 16ULL), itype);
                                };
                                bind_indices();
                                const auto draw = [&] { vkCmdDrawIndexed(frame_cmd, c.u2, 1, 0, c.i[0], 0); };
                                draw();
                                draw_not_under_black(draw);
                                note_draw(c.a0 ^ u64{static_cast<u32>(c.i[0])} << 32, c.u2);
                                draw_with_light(c.u0, [&] {
                                    bind_indices();  // The command buffer may be a new one: see flush_mid_submit
                                    draw();
                                });
                                shade_scene();
                                draw_count.fetch_add(1, std::memory_order_relaxed);
                            }
                        }
                        break;
                    }
                }
            }
        }

        end_rendering();
        if (counting_samples) end_sample_query();
        copy_sample_counts();
        if (presenter) bring_back_cuts(frame_cmd);
        vkEndCommandBuffer(frame_cmd);

        if (presenter) {
            handed_over = open_picture();
            handed_over.drawn_once = slot.results_fence;
            handed_over.values = std::move(values);
            handed_over.only_once = only_once;
            for (const LayoutBefore& b : layouts_before) {
                if (b.image.first == VK_IMAGE_LAYOUT_UNDEFINED || b.image.first == b.backing->layout) continue;
                handed_over.images.push_back(b.image);
                handed_over.images.back().last = b.backing->layout;
            }
        } else {
            auto si = vk_init<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
            si.commandBufferCount = 1;
            si.pCommandBuffers = &frame_cmd;
            const VkResult sr = vk.submit(1, &si, frame_fence);
            if (sr != VK_SUCCESS) {
                std::fprintf(stderr, "[b2_gfx] ERROR: vkQueueSubmit failed: %d (ring_cursor=%llu, ubo_sets=%u)\n",
                             static_cast<int>(sr), static_cast<unsigned long long>(ring_cursor), ubo_sets_used);
            }
        }
        last_submit = {cur_slot, last_submit.serial + 1u};
        slot.submit_serial = last_submit.serial;
        // Async GPU submit: DO NOT wait synchronously here — overlap RTX GPU with next frame's CPU!
        prof_ring_bytes += (ring_cursor > ring_slice_base) ? (ring_cursor - ring_slice_base) : 0ULL;
        prof_submit_ms += std::chrono::duration<double, std::milli>(SteadyClock::now() - t_sub_start).count();
    }

    // The finished frame as it goes to the window, with what it takes to make it smaller there
    ShownPicture shown_picture(const NvnTexture& t) {
        ShownPicture p{t.image, t.vk_format, scaled_rect(t.backing->scale, 0, 0, t.width, t.height).extent, {}};
        if (t.backing->scale == PictureScale{} || vk.is_headless()) return p;
        const u32 steps = halvings(p.size, vk.swapchain_extent());
        for (u32 step = 0; step < steps; ++step) {
            if (step == half_pictures.size()) {
                const VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                                (p.format == LightOutput::kPicture ? VK_IMAGE_USAGE_SAMPLED_BIT : 0u);
                auto half = make_picture(p.format, {p.size.width >> (step + 1), p.size.height >> (step + 1)}, usage);
                if (!half) return p;
                half_pictures.push_back(std::move(half));
            }
            p.halves.push_back(half_pictures[step]->image);
        }
        return p;
    }

    // Blits the finished frame to the window, keeping its aspect ratio. Skips the frame while minimized.
    void present_to_window(NvnTexture& src) {
        if (!vk.ensure_swapchain()) return;
        VkDevice dev = vk.device();
        FrameSlot& slot = frame_slots[cur_slot];
        // Wait only for this slot's PREVIOUS present (2 frames ago -> normally already signaled!)
        vkWaitForFences(dev, 1, &slot.present_fence, VK_TRUE, UINT64_MAX);

        u32 img_idx = 0;
        auto acquire = [&] {
            return vkAcquireNextImageKHR(dev, vk.swapchain(), UINT64_MAX, slot.img_avail_sem, VK_NULL_HANDLE, &img_idx);
        };
        VkResult ar = acquire();
        if (ar == VK_ERROR_OUT_OF_DATE_KHR) {  // Resized since the last frame; the semaphore was not signaled
            vk.mark_swapchain_stale();
            if (!vk.ensure_swapchain()) return;
            ar = acquire();
        }
        if (ar != VK_SUCCESS && ar != VK_SUBOPTIMAL_KHR) return;

        while (render_done_sems.size() < vk.swapchain_images().size()) {  // A new swapchain may have more images
            auto sci = vk_init<VkSemaphoreCreateInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO);
            VkSemaphore sem = VK_NULL_HANDLE;
            vkCreateSemaphore(dev, &sci, nullptr, &sem);
            render_done_sems.push_back(sem);
        }

        vkResetFences(dev, 1, &slot.present_fence);
        vkResetCommandBuffer(slot.present_cmd, 0);
        auto bi = vk_init<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(slot.present_cmd, &bi);

        transition_tex(slot.present_cmd, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        if (hdr) light_output.show(slot.present_cmd, cur_slot, shown_picture(src), img_idx);
        else copy_to_window(slot.present_cmd, shown_picture(src), vk.swapchain_images()[img_idx], vk.swapchain_extent());
        vkEndCommandBuffer(slot.present_cmd);

        VkSemaphore done_sem = render_done_sems[img_idx];
        const VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        auto si = vk_init<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
        si.waitSemaphoreCount = 1;
        si.pWaitSemaphores = &slot.img_avail_sem;
        si.pWaitDstStageMask = &wait_stage;
        si.commandBufferCount = 1;
        si.pCommandBuffers = &slot.present_cmd;
        si.signalSemaphoreCount = 1;
        si.pSignalSemaphores = &done_sem;
        vk.submit(1, &si, slot.present_fence);

        VkSwapchainKHR sc = vk.swapchain();
        auto pi = vk_init<VkPresentInfoKHR>(VK_STRUCTURE_TYPE_PRESENT_INFO_KHR);
        pi.waitSemaphoreCount = 1;
        pi.pWaitSemaphores = &done_sem;
        pi.swapchainCount = 1;
        pi.pSwapchains = &sc;
        pi.pImageIndices = &img_idx;
        const VkResult pr = vk.present(pi);
        if (ar == VK_SUBOPTIMAL_KHR || pr == VK_SUBOPTIMAL_KHR || pr == VK_ERROR_OUT_OF_DATE_KHR) vk.mark_swapchain_stale();
    }

    // The same with more pictures per second than the game: another thread draws and shows it
    void hand_over_picture(const NvnTexture* src, u32 steps) {
        vk.ensure_swapchain();
        GamePicture picture = std::exchange(handed_over, {});
        if (picture.draws != VK_NULL_HANDLE) given_serial = last_submit.serial;
        picture.steps = steps;
        if (src && src->backing->layout != VK_IMAGE_LAYOUT_UNDEFINED) {
            picture.shown = shown_picture(*src);
            picture.shown_layout = src->backing->layout;
        }
        presenter->add(std::move(picture));
    }

    // -------------------------------------------------------------------------
    // The menu over the game. While it is open the game is held at one picture, which is drawn again from what the game submitted
    // each time that an option changes. So all of them are seen at the same moment.
    // -------------------------------------------------------------------------
    std::unique_ptr<menu::GameMenu> menu;
    MenuOutput menu_output;
    platform::Settings followed;    // The options that the game has now
    bool follows_menu = false;      // From when it opens until the game goes on
    u32 steps_left = 0;             // Pictures that the game still makes before it is held
    u32 redraws_for_hud = 0;        // At most, for the pictures of the HUD that are made a part at a time
    bool hides_steps = false;       // They are not shown, because the menu is there already
    bool notes_uses = false;        // See note_use
    u64 noted_submissions = 1;      // Counts them
    bool redraws = false;           // The submission is not a new one
    u32 submissions = 0;            // For the picture that comes next
    std::vector<u64> last_handles;  // Of the last one
    std::vector<u64> programs_ahead;  // Whose shaders changed and still have to be compiled

    // A picture that the next submission reads before it writes it again
    struct KeptPicture {
        NvnTexture of;  // Only its size, its kind and its image
        std::unique_ptr<VkImageBacking> copy;
        bool was_large = false, is_finished = false;
        u64 changes = 0;
        decltype(VkImageBacking::light) light;
    };
    std::vector<KeptPicture> kept_pictures;

    static bool is_same(const std::weak_ptr<VkImageBacking>& a, const std::shared_ptr<VkImageBacking>& b) { return !a.owner_before(b) && !b.owner_before(a); }

    static NvnTexture kind_of(const NvnTexture& t) {
        NvnTexture kind;
        kind.flags = t.flags;
        kind.width = t.width;
        kind.height = t.height;
        kind.levels = t.levels;
        kind.array_layers = t.array_layers;
        kind.nvn_format = t.nvn_format;
        kind.vk_format = t.vk_format;
        kind.plain_format = t.plain_format;
        kind.is_depth = t.is_depth;
        kind.is_stencil = t.is_stencil;
        kind.more_light = t.more_light;
        kind.is_scene = t.is_scene;
        kind.image = t.image;
        kind.backing = t.backing;
        return kind;
    }

    // Outside of a rendering. All of a picture of this kind goes to another image, which can have another size, and more or less light.
    void copy_whole(VkCommandBuffer cmd, const NvnTexture& kind, VkImageBacking& from, VkImageBacking& to) {
        const VkImageAspectFlags aspect = tex_aspect(kind);
        const auto change = [&](VkImageBacking& b, VkImageLayout before, VkImageLayout now) {
            transition_raw(cmd, b.image, aspect, kind.levels, kind.array_layers, before, now);
            b.layout = now;
        };
        change(from, from.layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        change(to, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        const VkExtent2D size = scaled_rect(from.scale, 0, 0, kind.width, kind.height).extent, new_size = scaled_rect(to.scale, 0, 0, kind.width, kind.height).extent;
        if (from.scale == to.scale && from.format == to.format) {
            for (u32 level = 0; level < kind.levels; ++level) {
                VkImageCopy all{};
                all.srcSubresource = all.dstSubresource = {aspect, level, 0, kind.array_layers};
                all.extent = {std::max(1u, size.width >> level), std::max(1u, size.height >> level), 1};
                vkCmdCopyImage(cmd, from.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &all);
            }
        } else if (vk.image_format_has(kind.vk_format, VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT)) {
            VkImageBlit whole{};
            whole.srcSubresource = whole.dstSubresource = {aspect, 0, 0, kind.array_layers};
            whole.srcOffsets[1] = {static_cast<i32>(size.width), static_cast<i32>(size.height), 1};
            whole.dstOffsets[1] = {static_cast<i32>(new_size.width), static_cast<i32>(new_size.height), 1};
            const bool smooth = from.scale != to.scale && !kind.is_depth && !kind.is_stencil && kind.vk_format != VK_FORMAT_R32_SFLOAT;
            vkCmdBlitImage(cmd, from.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &whole, smooth ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
        } else {  // Only some depths. The game draws them again in every picture.
            constexpr VkClearDepthStencilValue kFar{1, 0};
            const VkImageSubresourceRange all{aspect, 0, kind.levels, 0, kind.array_layers};
            vkCmdClearDepthStencilImage(cmd, to.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &kFar, 1, &all);
        }
    }

    // Before the last picture that the game makes, with those that the two before it read
    void keep_pictures() {
        wait_idle();
        kept_pictures.clear();
        VkCommandBuffer cmd = vk.begin_immediate();
        const auto keep = [&](const NvnTexture& t, bool is_ours) {
            if (!t.backing || t.target == 2) return;
            const bool large = t.backing->is_large_now;
            VkImageBacking& now = large ? *t.backing->large->backing : *t.backing;
            if (now.layout == VK_IMAGE_LAYOUT_UNDEFINED || !(is_ours || now.is_gpu_written)) return;
            bool reads = false, writes = false;
            for (const VkImageBacking* b : {t.backing.get(), t.backing->large ? t.backing->large->backing.get() : nullptr}) {
                if (!b) continue;
                for (const VkImageBacking::Use& use : b->uses) {
                    if (use.submission + 2 <= noted_submissions) continue;
                    reads |= use.reads_first;
                    writes |= use.writes;
                }
            }
            // The ones that follow the options would lose a little each time that they change their size
            if (!reads || !(writes || is_ours || is_screen_picture(t) || is_shadow_map(t))) return;
            if (std::ranges::any_of(kept_pictures, [&](const KeptPicture& k) { return k.of.backing == t.backing; })) return;
            KeptPicture k{kind_of(t), make_picture(t.vk_format, scaled_rect(now.scale, 0, 0, t.width, t.height).extent, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, t.levels, t.array_layers),
                          large, now.is_finished, now.changes, now.light};
            if (!k.copy) return;  // There is no memory for it. It will have what the last picture left there.
            k.copy->scale = now.scale;
            copy_whole(cmd, t, now, *k.copy);
            kept_pictures.push_back(std::move(k));
        };
        for (const auto& [_, t] : textures) keep(t, false);
        for (const NvnTexture* picture : {&light_picture, &held_picture}) keep(*picture, true);
        vk.end_immediate(cmd);
    }

    void bring_back_pictures() {
        if (kept_pictures.empty()) return;
        VkCommandBuffer cmd = vk.begin_immediate();
        for (KeptPicture& k : kept_pictures) {
            VkImageBacking& its = *k.of.backing;
            its.is_large_now = k.was_large && has_two_sizes(k.of) && large_version(k.of);
            VkImageBacking& now = its.is_large_now ? *its.large->backing : its;
            copy_whole(cmd, k.of, *k.copy, now);
            now.is_gpu_written = true;
            now.is_finished = k.is_finished;
            now.cut_is_current = false;
            now.changes = k.changes;
            now.light = k.light;
        }
        vk.end_immediate(cmd);
    }

    // The last picture of the game once more, with the options as they are now
    void redraw() {
        cur_slot = (cur_slot + 1u) % frames_in_flight;  // The last one may not have given its results to the game yet
        wait_idle();
        bring_back_pictures();
        redraws = true;
        usual_copy_in = usual_copy_before;
        submit_commands(static_cast<u32>(last_handles.size()), last_handles.data());
        if (presenter) {
            handed_over.again = true;
            hand_over_picture(nullptr, 1);
        }
        wait_idle();
        redraws = false;
    }

    // Gives the pictures of the game the sizes and the light that the options have now, with what was in them. The graphics card must be idle.
    void resize_pictures() {
        half_pictures.clear();
        for (CutPicture& cut : cut_pictures) {
            if (cut.view != VK_NULL_HANDLE) vkDestroyImageView(vk.device(), cut.view, nullptr);
            cut = {};
        }
        most_cut_pictures = kCutPictures;
        for (LightPlace& place : light_places) {
            if (place.view != VK_NULL_HANDLE) vkDestroyImageView(vk.device(), place.view, nullptr);
            place = {};
        }

        // One at a time, so that there is never memory for all of them twice
        const auto replace = [&](const std::shared_ptr<VkImageBacking>& before, const NvnTexture& now) {
            for (KeptPicture& k : kept_pictures) {
                if (k.of.backing == before) k.of = kind_of(now);
                if (is_same(k.light.in, before)) k.light.in = now.backing;
            }
            if (!hdr) return;
            for (auto& [_, t] : textures) {
                if (t.backing && is_same(t.backing->light.in, before)) t.backing->light.in = now.backing;
            }
        };
        const auto fill = [&](const NvnTexture& kind, VkImageBacking& from, VkImageBacking& to) {
            to.is_gpu_written = from.is_gpu_written;
            to.is_finished = from.is_finished;
            to.changes = from.changes;
            to.light = from.light;
            to.copied_in = from.copied_in;
            to.copies = from.copies;
            to.uses = from.uses;
            if (from.layout == VK_IMAGE_LAYOUT_UNDEFINED) return;
            VkCommandBuffer cmd = vk.begin_immediate();
            copy_whole(cmd, kind, from, to);
            vk.end_immediate(cmd);
        };
        std::unordered_map<const VkImageBacking*, std::vector<NvnTexture*>> images;  // With the textures that share them
        for (auto& [_, t] : textures) {
            if (!t.backing || !(is_screen_picture(t) || is_shadow_map(t))) continue;
            const bool other_large = t.backing->large && t.backing->large->backing && t.backing->large->backing->scale != screen_scale;
            const bool other_light = light_for(t) != std::pair{t.more_light, t.is_scene};
            if (t.backing->scale != wanted_scale(t) || other_large || other_light) images[t.backing.get()].push_back(&t);
        }
        std::unordered_set<const NvnTexture*> made;
        for (const auto& [_, shared] : images) {
            const std::shared_ptr<VkImageBacking> before = shared[0]->backing;
            std::erase_if(backing_cache, [&](const auto& c) { return is_same(c.second, before); });
            for (NvnTexture* t : shared) {
                destroy_views(*t);
                t->backing.reset();
                t->image = VK_NULL_HANDLE;
            }
            for (NvnTexture* t : shared) {
                create_texture_vk(*t);
                made.insert(t);
            }
            NvnTexture& t = *shared[0];
            if (!t.backing) continue;
            VkImageBacking& from = before->is_large_now ? *before->large->backing : *before;
            t.backing->is_large_now = before->is_large_now && has_two_sizes(t) && large_version(t);
            fill(t, from, *current(t).backing);
            if (t.backing->is_large_now) t.backing->uses = before->uses;
            replace(before, t);
        }
        for (auto [picture, missing] : {std::pair{&light_picture, &no_light_picture}, std::pair{&held_picture, &no_held_picture}}) {
            *missing = false;
            const bool used = hdr && !scene_light;
            if (!picture->backing || (used && picture->backing->scale == screen_scale)) continue;
            const std::shared_ptr<VkImageBacking> before = picture->backing;
            const u32 width = picture->width, height = picture->height;
            vkDestroyImageView(vk.device(), picture->attach_view, nullptr);
            *picture = {};
            if (used) {
                *missing = !make_light_picture(*picture, width, height, screen_scale);
                if (*missing) *picture = {};
                else fill(*picture, *before, *picture->backing);
            }
            replace(before, *picture);
        }
        std::erase_if(kept_pictures, [](const KeptPicture& k) { return !k.of.backing; });

        for (u32 i = 0; i < kMaxBindlessTextures; ++i) {
            NvnTexture* const t = bound_tex_slots[i];
            if (!t || !made.contains(t)) continue;
            bound_tex_views[i] = create_custom_view(*t, bound_tex_kinds[i] ? &*bound_tex_kinds[i] : nullptr, true);
            write_picture_slot(i, bound_tex_views[i], bound_tex_binding[i]);
        }
    }

    // The sizes in the configuration changed, or the upscaler, or `hdr` and `scene_light`, or the frame rate, or what takes the memory
    // for them. The graphics card must be idle.
    void follow_sizes(bool other_upscaler, bool other_model, bool other_light, bool other_rate) {
        const PictureScale screen = screen_scale, scene = scene_scale, shadows = shadow_scale;
        if (other_upscaler) change_upscaler();
        const bool had_upscaler = upscaler != nullptr;
        choose_sizes();
        if (screen_scale != screen) say_resolution();
        if (shadow_scale != shadows) say_shadow_resolution();
        const bool other_scene = screen_scale != screen || scene_scale != scene;
        const bool upscales = upscaler && (other_scene || other_upscaler || other_model || other_light);
        if (upscales) scene_upscaler.stop();
        if (other_scene) ambient_occlusion.stop();
        if (other_scene || other_upscaler || other_light || shadow_scale != shadows) resize_pictures();
        if (upscales) start_upscaler("");
        if (other_upscaler || other_light || other_rate || (upscales && !upscaler)) make_presenter();
        const bool lost_upscaler = had_upscaler && !upscaler;  // It did not start, or its presenter did not
        if (other_upscaler || other_light || lost_upscaler) forget_shaders();
        if (lost_upscaler) resize_pictures();
        if (const platform::Upscaler which = nvn_config().upscaler; (upscales || other_upscaler || lost_upscaler) && which != platform::Upscaler::Off) {
            menu->set_upscaler(which, upscaler ? menu::UpscalerState::Ready : menu::UpscalerState::CannotRun);
        }
        if (!other_scene) return;
        if (hud_wanted() != std::pair{hud_quality, hud_times}) restart_hud_quality();
        make_samplers_again();
    }

    // What the options change in the code of the shaders is there the next time that each one is drawn. The others follow little by little.
    void forget_shaders() {
        programs_ahead.clear();
        for (auto& [va, program] : programs) {
            for (NvnProgramStage& s : program.stages) {
                s.compiled = {};
                s.module = VK_NULL_HANDLE;
                s.shader_hash = 0;
                s.variants.clear();
                s.motion_variants.clear();
            }
            programs_ahead.push_back(va);
        }
    }
    void compile_some_ahead(double milliseconds) {
        const auto end = SteadyClock::now() + std::chrono::duration<double, std::milli>(milliseconds);
        while (!programs_ahead.empty() && SteadyClock::now() < end) {
            const auto program = programs.find(programs_ahead.back());
            programs_ahead.pop_back();
            if (program != programs.end()) compile_ahead(program->second);
        }
    }

    // How to see it: the same picture drawn again, or the next ones of the game. For another View it takes one more of them, because some
    // effects of the game, like what is out of focus, read the picture before.
    enum class Change { None, Redraw, Step, View };

    // Only the options that the menu changed. The command line may have other values than the settings file.
    Change follow_options(const platform::Settings& now) {
        using Options = platform::Settings;
        if (now == followed) return Change::None;
        const Options before = std::exchange(followed, now);
        NvnBackendConfig& cfg = nvn_config();
        rt::GameOptions& game = rt::g_game_options;
        const auto take = [&](auto Options::* option, auto& to) {
            if (before.*option == now.*option) return false;
            to = static_cast<std::remove_reference_t<decltype(to)>>(now.*option);
            return true;
        };

        platform::InputConfig& input = platform::input_config();
        take(&Options::mouse_speed, input.mouse_speed);
        take(&Options::invert_mouse_y, input.invert_mouse_y);
        take(&Options::cutscenes_60fps, game.scenes_60fps);
        if (before.loudness() != now.loudness()) platform::audio_config().master_volume = now.loudness();
        if (take(&Options::vsync, cfg.vsync)) vk.set_vsync(cfg.vsync);
        bool window = take(&Options::window_mode, cfg.window_mode);
        window |= take(&Options::resolution_width, cfg.width);
        window |= take(&Options::resolution_height, cfg.height);
        window |= take(&Options::monitor, cfg.monitor);
        if (window) vk.change_window(cfg.window_mode, cfg.width, cfg.height, cfg.monitor);
        bool sizes = false;
        if (now.aspect_ratio != before.aspect_ratio) {
            cfg.shape_width = platform::kAspectRatios[now.aspect_ratio].width;
            cfg.shape_height = platform::kAspectRatios[now.aspect_ratio].height;
            sizes = true;
        }
        if (window || sizes) {
            vk.ensure_swapchain();
            sizes |= wanted_shape() != picture_shape;
            picture_shape = wanted_shape();
        }

        // The code of the game reads these, some of them for the picture after the next one
        bool view = take(&Options::field_of_view, game.field_of_view);
        bool step = take(&Options::object_distance, game.object_distance);
        step |= take(&Options::shadow_distance, game.shadow_distance);
        step |= take(&Options::steady_shadows, game.steady_shadows);

        bool light = take(&Options::hdr, cfg.hdr);
        light |= take(&Options::hdr_peak, cfg.hdr_peak);
        light |= take(&Options::hdr_picture, cfg.hdr_picture);
        light |= take(&Options::hdr_hud, cfg.hdr_hud);
        light |= take(&Options::hdr_srgb_gamma, cfg.hdr_srgb_gamma);
        take(&Options::hdr_highlights, cfg.hdr_highlights);
        const bool other_light = wanted_light() != std::pair{hdr, scene_light};
        if (other_light) {
            wait_idle();
            change_light();
        }
        if (light) {
            vk.set_light(hdr ? cfg.hdr : platform::Hdr::Off, cfg.hdr_peak, cfg.hdr_picture, cfg.hdr_hud, cfg.hdr_srgb_gamma);
            vk.ensure_swapchain();
        }
        if (take(&Options::gpu_texture_decoding, cfg.gpu_texture_decoding)) {  // For the textures that are still to come
            if (cfg.gpu_texture_decoding) start_texture_decoder();
            else std::fprintf(stderr, "[b2_gfx] Texture decoding: CPU\n");
        }

        bool other_upscaler = false;
        if (now.upscaler != before.upscaler && (now.upscaler == platform::Upscaler::Off || library_of(now.upscaler).can_start)) {
            other_upscaler = now.upscaler != cfg.upscaler;
            cfg.upscaler = now.upscaler;
        }
        sizes |= take(&Options::internal_height, cfg.internal_height);
        sizes |= take(&Options::upscaler_quality, cfg.upscaler_quality);
        const bool model = take(&Options::dlss_model, cfg.dlss_model) && cfg.upscaler == platform::Upscaler::Dlss;
        other_upscaler |= (sizes || model) && !upscaler && library_of(cfg.upscaler).can_start;  // It may start with these
        const bool shadows = take(&Options::shadow_scale, cfg.shadow_scale);
        const bool shade = take(&Options::ambient_occlusion, cfg.ambient_occlusion);
        bool shaders = take(&Options::sharper_textures, cfg.sharper_textures);
        shaders |= take(&Options::clean_shadows, cfg.clean_shadows);
        const bool filter = take(&Options::anisotropy, cfg.anisotropy);
        bool hud = take(&Options::hud_quality, cfg.hud_quality);
        hud |= take(&Options::button_icons, cfg.button_icons);
        const bool rate = take(&Options::frame_rate, cfg.frame_rate);
        const bool draws = other_upscaler || model || sizes || shadows || shade || shaders || filter || hud || other_light;
        if (draws || rate) wait_idle();
        const bool had_shade = ambient_occlusion.ready();
        const float wider = game.wider;
        if (other_upscaler || model || sizes || shadows || shade || other_light || rate) follow_sizes(other_upscaler, model, other_light, rate);
        view |= game.wider != wider;
        if (rate) say_frame_rate();
        if (shade) ambient_occlusion.stop();
        if (cfg.ambient_occlusion != platform::AmbientOcclusion::Off && !ambient_occlusion.ready()) start_ambient_occlusion();
        if (ambient_occlusion.ready() != had_shade || shaders) forget_shaders();
        if (hud) restart_hud_quality();
        if (filter) choose_anisotropy();
        if (filter || hud) make_samplers_again();
        if (view) return Change::View;
        return step || shadows ? Change::Step : draws || (light && hdr) ? Change::Redraw : Change::None;
    }

    // The library of an upscaler that was not used yet. The one from NVIDIA takes almost three seconds.
    bool starts_library(const platform::Settings& now) {
        const UpscalerLibrary& u = library_of(now.upscaler);
        return now.upscaler != followed.upscaler && u.can_start && !u.loaded;
    }

    // False when Windows cannot draw the menu
    bool show_menu(const NvnTexture& picture) {
        if (!vk.ensure_swapchain()) return true;  // Minimized
        const VkExtent2D window = vk.swapchain_extent();
        try {
            menu_output.show(shown_picture(picture), picture.backing->layout, hdr ? &light_output : nullptr, menu->picture(window.width, window.height));
            return true;
        } catch (const std::runtime_error& e) {
            std::fprintf(stderr, "[b2_gfx] ERROR: there is no menu over the game: %s\n", e.what());
            return false;
        }
    }

    // After each picture of the game. While the menu holds the game, this does not return.
    void follow_menu(const NvnTexture* picture, u64 frame) {
        if (!follows_menu) {
            if (!menu->is_open()) return;
            // The game does not hear the player from now on, and makes some more pictures, which show what it reads from the ones before
            follows_menu = notes_uses = true;
            steps_left = 3;
            platform::input_hold(true, vk.window());
            return;
        }
        if (steps_left > 0 && --steps_left == 1) keep_pictures();
        if (steps_left > 0) return;
        if (picture && picture->backing) return hold_game(*picture, frame);
        steps_left = 2;
        if (!menu->is_open()) let_game_go();
    }

    void hold_game(const NvnTexture& picture, u64 frame) {
        constexpr double kRest = 0.12;  // Seconds without another change, for who goes through the choices of an option
        constexpr u32 kSettle = 32;     // Pictures that an upscaler takes to be at its best
        constexpr auto kTurn = std::chrono::microseconds(16667);
        rt::hold_game_time(true);
        notes_uses = hides_steps = false;
        wait_idle();
        const bool can_redraw = submissions == 1;
        u32 redraws_left = upscaler && can_redraw ? kSettle : 0;
        for (;;) {
            const auto start = SteadyClock::now();
            if (!vk.poll_events()) leave_program(frame);
            const double now = static_cast<double>(SDL_GetTicksNS()) / 1e9;
            menu->update(now);
            const bool open = menu->is_open();
            if (!open || now - menu->changed_at() > kRest) {
                const bool waits = open && starts_library(menu->wanted());
                if (waits) {
                    menu->set_waits(true);
                    show_menu(picture);
                }
                const Change change = follow_options(menu->wanted());
                if (waits) menu->set_waits(false);
                if (!open) break;
                if (change != Change::None) redraws_for_hud = 600;
                if (change == Change::View) return let_game_step(3);
                if (change == Change::Step || (change == Change::Redraw && !can_redraw)) return let_game_step(2);
                if (change == Change::Redraw) redraws_left = upscaler ? kSettle : 1;
            }
            if (redraws_left == 0 && change_buttons()) return let_game_step(2);
            if (redraws_left == 0 && redraws_for_hud > 0 && can_redraw && (larger_pictures.has_work() || button_pictures.has_work())) {
                redraws_left = 1;
                --redraws_for_hud;
            }
            if (redraws_left > 0) {
                redraw();
                --redraws_left;
            }
            compile_some_ahead(4.0);
            vk.show_cursor(menu->uses_mouse());
            if (!show_menu(picture)) {
                vk.set_event_taker(nullptr);
                menu.reset();
                break;
            }
            std::this_thread::sleep_until(start + kTurn);
        }
        let_game_go();
    }

    void let_game_step(u32 pictures) {
        menu_output.finish();
        steps_left = pictures;
        notes_uses = hides_steps = true;
        platform::audio_config().quiet = true;
        has_present_deadline = false;
        rt::hold_game_time(false);
    }

    void let_game_go() {
        if (menu) {
            rt::g_cheats = menu->cheats();
            if (const auto place = menu->take_place()) rt::go_to(*place);
        }
        menu_output.finish();
        wait_idle();
        kept_pictures.clear();
        follows_menu = notes_uses = hides_steps = false;
        steps_left = redraws_for_hud = 0;
        vk.show_cursor(false);
        platform::audio_config().quiet = false;
        platform::input_hold(false, vk.window());
        has_present_deadline = false;
        prof_frames = 0;
        rt::hold_game_time(false);
    }

    [[noreturn]] void leave_program(u64 frame) {
        if (menu) menu->save();
        std::fprintf(stderr, "[b2_gfx] Exiting at frame %llu.\n", static_cast<unsigned long long>(frame));
        end_program();
    }

    [[noreturn]] void end_program() {
        std::fflush(stderr);
        shutdown_unlocked();
#ifdef B2_RECORD_PROFILE
        __llvm_profile_write_file();
#endif
        std::_Exit(0);
    }

    // -------------------------------------------------------------------------
    // Present NVNwindow Texture to Real Vulkan Swapchain + Optional PNG Readback
    // -------------------------------------------------------------------------
    void present_texture(u64 win_va, u32 tex_index) {
        const auto t_pres0 = SteadyClock::now();
        const auto& cfg = nvn_config();
        const u64 f = frame_count.fetch_add(1) + 1;
        if (prof_frames == 0) prof_window_start = t_pres0;

        NvnTexture* src_tex = nullptr;
        auto wit = windows.find(win_va);
        if (wit != windows.end() && tex_index < wit->second.textures.size()) {
            auto tit = textures.find(wit->second.textures[tex_index]);
            if (tit != textures.end() && tit->second.image != VK_NULL_HANDLE) {
                src_tex = &tit->second;
            }
        }

        // Real Vulkan Swapchain Blit & Present (when not headless!)
        u32 present_interval = 1u;
        if (wit != windows.end() && wit->second.present_interval >= 1u) {
            present_interval = std::min(wit->second.present_interval, 2u);
        }
        if (presenter) hand_over_picture(hides_steps ? nullptr : src_tex, present_interval);

        // Optional PNG screenshot capture at key frames!
        if (src_tex && !cfg.screenshot_dir.empty()) {
            const bool want_shot = (f == 10 || f == 30 || f == 60 || f == 90 || f == 120 ||
                                    f == 180 || f == 240 || f == 300 || (f % 100 == 0) ||
                                    (cfg.max_frames != 0 && f == cfg.max_frames));
            if (want_shot) {
                capture_screenshot(*src_tex, f, cfg.screenshot_dir);
            }
        }

        if (initialized && !vk.is_headless()) {
            if (src_tex && !presenter && !hides_steps) present_to_window(*src_tex);
            if (!vk.poll_events()) leave_program(f);
            if (menu) {
                change_buttons();
                follow_menu(src_tex, f);
            }
            submissions = 0;
            compile_some_ahead(1.0);

            // Drift-free 60.000 Hz frame pacer (matches Switch VSync 1:1 for locked Wwise audio sync on 60/120/144/240Hz displays!)
            if (!cfg.uncapped) {
                const auto target_ns = std::chrono::nanoseconds(16666667LL * static_cast<long long>(present_interval));
                const auto now = SteadyClock::now();
                if (!has_present_deadline || now > next_present_deadline + target_ns * 2) {
                    next_present_deadline = now + target_ns;
                    has_present_deadline = true;
                } else {
                    if (now < next_present_deadline) {
                        const auto rem = next_present_deadline - now;
                        if (rem > std::chrono::microseconds(2000)) {
                            std::this_thread::sleep_for(rem - std::chrono::microseconds(1500));
                        }
                        while (SteadyClock::now() < next_present_deadline) {
                            std::this_thread::yield();
                        }
                    }
                    next_present_deadline += target_ns;
                }
            }
        } else if (cfg.vsync_ms > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(cfg.vsync_ms));
        }

        // Rotate to the next in-flight frame slot
        cur_slot = (cur_slot + 1u) % frames_in_flight;

        // Publish latest keyboard + mouse + gamepad + scripted inputs for nn::hid!
        b2::platform::input_end_frame(f, vk.window());
        const auto t_pres1 = SteadyClock::now();
        prof_present_ms += std::chrono::duration<double, std::milli>(t_pres1 - t_pres0).count();
        ++prof_frames;

        if (cfg.log_performance && (f <= 5 || (f % 100) == 0 || (cfg.max_frames != 0 && f == cfg.max_frames))) {
            const double wall_ms = std::chrono::duration<double, std::milli>(t_pres1 - prof_window_start).count();
            const double nf = std::max(1.0, static_cast<double>(prof_frames));
            const double ms_per_f = wall_ms / nf;
            const double fps = (ms_per_f > 0.001) ? (1000.0 / ms_per_f) : 0.0;
            const u64 cur_draws = draw_count.load();
            const double dpf = static_cast<double>(cur_draws - prof_draws_prev) / nf;
            std::fprintf(stderr,
                         "[b2_gfx] FRAME #%llu | %.1f FPS (%.1f ms/f, sub=%.1f ms, draws=%.0f/f, pipes=%zu)\n",
                         static_cast<unsigned long long>(f), fps, ms_per_f,
                         prof_submit_ms / nf, dpf, pipeline_cache.size());
            if (presenter) {
                const u64 shown = presenter->shown(), early = presenter->finished_early();
                std::fprintf(stderr, "[b2_gfx]   shown: %.1f FPS, %llu pictures closed early\n", static_cast<double>(shown - prof_shown_prev) * 1000.0 / std::max(wall_ms, 0.001),
                             static_cast<unsigned long long>(early - prof_early_prev));
                prof_shown_prev = shown;
                prof_early_prev = early;
            }
            std::fflush(stderr);
            prof_window_start = t_pres1;
            prof_frames = 0;
            prof_submits = 0;
            prof_flushes = 0;
            prof_draws_prev = cur_draws;
            prof_ring_bytes = 0;
            prof_submit_ms = prof_wait_ms = prof_tex_ms = prof_desc_ms = prof_present_ms = prof_flush_ms = 0.0;
        }

        if (cfg.max_frames != 0 && f >= cfg.max_frames) {
            if (!cfg.dump_gfx_dir.empty()) {
                std::error_code ec;
                std::filesystem::create_directories(cfg.dump_gfx_dir, ec);
                std::ofstream tf(std::filesystem::path(cfg.dump_gfx_dir) / "textures_summary.txt");
                if (tf) {
                    std::map<std::string, u32> hist;
                    for (const auto& [_, tex] : textures) {
                        const auto fi = nvn_format_info(tex.nvn_format);
                        char key[160];
                        std::snprintf(key, sizeof(key),
                                      "fmt=%3u(%-16s) vk=%3d tgt=%u pkg=%u astc=%u lay0=0x%02x flags=0x%x",
                                      tex.nvn_format, fi.name, static_cast<int>(tex.vk_format),
                                      tex.target, tex.has_packaged ? 1u : 0u, tex.decode_astc ? 1u : 0u,
                                      tex.packaged_layout[0], tex.flags);
                        hist[key]++;
                    }
                    tf << "Total live textures: " << textures.size() << "\n";
                    for (const auto& [k, cnt] : hist) {
                        tf << "  " << cnt << "x  " << k << "\n";
                    }
                    tf << "\nNon-packaged (pkg=0) textures:\n";
                    for (const auto& [tva, tex] : textures) {
                        if (!tex.has_packaged) {
                            const auto fi = nvn_format_info(tex.nvn_format);
                            u32 pflags = 0;
                            auto pit = pools.find(tex.pool_va);
                            if (pit != pools.end()) pflags = pit->second.flags;
                            char line[256];
                            std::snprintf(line, sizeof(line),
                                          "  tex=0x%llx %ux%ux%u lvls=%u tgt=%u fmt=%u(%s) tfl=0x%x pfl=0x%x stride=%u cpu=0x%llx flushes=%u\n",
                                          static_cast<unsigned long long>(tva), tex.width, tex.height, tex.depth,
                                          tex.levels, tex.target, tex.nvn_format, fi.name, tex.flags, pflags,
                                          tex.stride, static_cast<unsigned long long>(tex.cpu_va), tex.flush_count);
                            tf << line;
                        }
                    }
                    tf << "\nSample textures (up to 60 non-RT):\n";
                    u32 printed = 0;
                    for (const auto& [tva, tex] : textures) {
                        if (tex.has_packaged && printed < 60) {
                            const auto fi = nvn_format_info(tex.nvn_format);
                            char line[256];
                            std::snprintf(line, sizeof(line),
                                          "  tex=0x%llx %ux%ux%u lvls=%u tgt=%u fmt=%u(%s) astc=%u lay=[%02x %02x %02x %02x %02x %02x %02x %02x] stride=%u cpu=0x%llx\n",
                                          static_cast<unsigned long long>(tva), tex.width, tex.height, tex.depth,
                                          tex.levels, tex.target, tex.nvn_format, fi.name, tex.decode_astc ? 1u : 0u,
                                          tex.packaged_layout[0], tex.packaged_layout[1], tex.packaged_layout[2], tex.packaged_layout[3],
                                          tex.packaged_layout[4], tex.packaged_layout[5], tex.packaged_layout[6], tex.packaged_layout[7],
                                          tex.stride, static_cast<unsigned long long>(tex.cpu_va));
                            tf << line;
                            ++printed;
                        }
                    }
                }
            }
            std::fprintf(stderr, "[b2_gfx] Reached --max-frames=%llu cleanly. Exiting.\n",
                         static_cast<unsigned long long>(cfg.max_frames));
            end_program();
        }
    }

    void capture_screenshot(NvnTexture& t, u64 frame_num, const std::string& dir) {
        const VkExtent2D size = scaled_rect(t.backing->scale, 0, 0, t.width, t.height).extent;
        const u64 bytes = static_cast<u64>(size.width) * size.height * (t.more_light ? 8ULL : 4ULL);
        const u64 roff = 65536ULL;  // safe after device idle
        if (bytes == 0 || bytes > slots_made * kRingSliceSize - roff) return;
        wait_idle();

        VkCommandBuffer cmd = vk.begin_immediate();
        transition_tex(cmd, t, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        VkBufferImageCopy bic{};
        bic.bufferOffset = roff;
        bic.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        bic.imageExtent = {size.width, size.height, 1};
        vkCmdCopyImageToBuffer(cmd, t.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, ring_buf, 1, &bic);
        make_copies_host_visible(cmd);
        vk.end_immediate(cmd);

        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        char fname[64];
        std::snprintf(fname, sizeof(fname), "frame_%04llu.png", static_cast<unsigned long long>(frame_num));
        const auto out_path = std::filesystem::path(dir) / fname;
        const bool swap_rb = (t.vk_format == VK_FORMAT_B8G8R8A8_UNORM || t.vk_format == VK_FORMAT_B8G8R8A8_SRGB);

        // The ring is uncached for the CPU: copy it once instead of reading it byte by byte
        std::vector<u8> pixels(ring_mapped + roff, ring_mapped + roff + bytes);
        if (t.more_light) pixels = cut_to_8_bits(pixels);

        // Compute quick non-black pixel percentage for diagnostics
        const u8* px = pixels.data();
        u64 non_black = 0;
        const u64 total = static_cast<u64>(size.width) * size.height;
        for (u64 i = 0; i < total; ++i) {
            if ((px[i * 4 + 0] | px[i * 4 + 1] | px[i * 4 + 2]) != 0) ++non_black;
        }
        write_rgba8_png(out_path, size.width, size.height, px, swap_rb);
        std::fprintf(stderr, "[b2_gfx] Saved screenshot %s (%ux%u, %.1f%% non-black)\n",
                     out_path.string().c_str(), size.width, size.height,
                     total ? (100.0 * static_cast<double>(non_black) / static_cast<double>(total)) : 0.0);
        std::fflush(stderr);
    }
};

NvnVulkanEngine g_eng;
NvnBackendConfig g_cfg;

// =============================================================================
// NVN C-API HLE Handlers (All 163+ Called Functions!)
// =============================================================================

void nvn_ret_true(CpuContext& ctx) { ctx.x[0] = 1; }

void nvn_device_initialize(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_eng.mtx);
    g_eng.ensure_init();
    ctx.x[0] = 1;
}

void nvn_device_set_window_origin_mode(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_eng.mtx);
    g_eng.window_origin_upper_left = (ctx.x[1] == 1);
    std::fprintf(stderr, "[b2_gfx] nvnDeviceSetWindowOriginMode(%u -> %s)\n",
                 static_cast<u32>(ctx.x[1]), g_eng.window_origin_upper_left ? "UPPER_LEFT" : "LOWER_LEFT");
}

void nvn_device_set_depth_mode(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_eng.mtx);
    g_eng.depth_zero_to_one = (ctx.x[1] == 1);
    std::fprintf(stderr, "[b2_gfx] nvnDeviceSetDepthMode(%u -> %s)\n",
                 static_cast<u32>(ctx.x[1]), g_eng.depth_zero_to_one ? "ZERO_TO_ONE" : "MINUS_ONE_TO_ONE");
}

void nvn_device_get_texture_handle(CpuContext& ctx) {
    const u32 tex_id = static_cast<u32>(ctx.x[1]);
    const u32 smp_id = static_cast<u32>(ctx.x[2]);
    ctx.x[0] = (static_cast<u64>(smp_id) << 20) | (tex_id & 0xFFFFFu);
}

void nvn_device_finalize_cmd_handle(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_eng.mtx);
    g_eng.submitted_handles.erase(ctx.x[1]);
}

// ---- MemoryPool ----
void nvn_mp_bld_set_defaults(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_eng.mtx);
    g_eng.pool_builders[ctx.x[0]] = NvnMemPoolBuilder{};
}
void nvn_mp_bld_set_flags(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_eng.mtx);
    g_eng.pool_builders[ctx.x[0]].flags = static_cast<u32>(ctx.x[1]);
}
void nvn_mp_bld_set_storage(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_eng.mtx);
    auto& b = g_eng.pool_builders[ctx.x[0]];
    b.cpu_va = ctx.x[1];
    b.size = ctx.x[2];
}
void nvn_mp_init(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_eng.mtx);
    const u64 pool_va = ctx.x[0];
    const auto b = g_eng.pool_builders[ctx.x[1]];
    NvnMemPool p{};
    p.pool_va = pool_va;
    p.cpu_va = b.cpu_va;
    p.size = b.size;
    p.flags = b.flags;
    p.gpu_va = b.cpu_va ? b.cpu_va : g_eng.next_gpu_addr.fetch_add((b.size + 0xFFFFULL) & ~0xFFFFULL);
    g_eng.pools[pool_va] = p;
    if (p.size > 0) g_eng.gpu_range_to_pool[p.gpu_va] = pool_va;
    ctx.x[0] = 1;
}
void nvn_mp_finalize(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_eng.mtx);
    auto it = g_eng.pools.find(ctx.x[0]);
    if (it != g_eng.pools.end()) {
        if (it->second.vk_buf) {
            g_eng.wait_idle();
            vkDestroyBuffer(g_eng.vk.device(), it->second.vk_buf, nullptr);
            vkFreeMemory(g_eng.vk.device(), it->second.vk_mem, nullptr);
        }
        g_eng.gpu_range_to_pool.erase(it->second.gpu_va);
        g_eng.pools.erase(it);
    }
}
void nvn_mp_map(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_eng.mtx);
    auto it = g_eng.pools.find(ctx.x[0]);
    ctx.x[0] = (it != g_eng.pools.end()) ? it->second.cpu_va : 0;
}
void nvn_mp_get_size(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_eng.mtx);
    auto it = g_eng.pools.find(ctx.x[0]);
    ctx.x[0] = (it != g_eng.pools.end()) ? it->second.size : 0;
}
void nvn_mp_get_flags(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_eng.mtx);
    auto it = g_eng.pools.find(ctx.x[0]);
    ctx.x[0] = (it != g_eng.pools.end()) ? it->second.flags : 0;
}
void nvn_mp_get_buf_addr(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_eng.mtx);
    auto it = g_eng.pools.find(ctx.x[0]);
    ctx.x[0] = (it != g_eng.pools.end()) ? it->second.gpu_va : 0;
}
void nvn_mp_flush_range(CpuContext& ctx) {
    const auto t0 = NvnVulkanEngine::SteadyClock::now();
    std::lock_guard<std::mutex> lk(g_eng.mtx);
    ++g_eng.prof_flushes;
    const u64 pool_va = ctx.x[0];
    const u64 off = ctx.x[1];
    const u64 sz = ctx.x[2];
    // Mark ONLY textures belonging to this flushed pool dirty (O(pool_textures) instead of O(all textures)!)
    auto ptit = g_eng.pool_textures.find(pool_va);
    if (ptit != g_eng.pool_textures.end()) {
        for (u64 tva : ptit->second) {
            auto tit = g_eng.textures.find(tva);
            if (tit == g_eng.textures.end()) continue;
            auto& t = tit->second;
            if (t.backing && t.backing->is_gpu_written) continue;  // Do not clobber GPU-written / readback textures!
            if (t.pool_offset < off + sz && t.pool_offset + t.storage_size > off) {
                ++t.flush_count;
                if (!t.dirty_cpu_upload) {
                    t.dirty_cpu_upload = true;
                    g_eng.dirty_tex_queue.push_back(tva);
                }
            }
        }
    }
    g_eng.prof_flush_ms += std::chrono::duration<double, std::milli>(NvnVulkanEngine::SteadyClock::now() - t0).count();
}
void nvn_mp_invalidate_range(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_eng.mtx);
    if (!g_eng.initialized) return;
    const u64 pool_va = ctx.x[0];
    const u64 off = ctx.x[1];
    const u64 sz = ctx.x[2];
    auto pit = g_eng.pools.find(pool_va);
    if (pit == g_eng.pools.end() || pit->second.cpu_va == 0 || sz == 0) return;
    const u64 req_start = pit->second.cpu_va + off;
    const u64 req_end = req_start + sz;
    for (auto* fs : g_eng.slots_oldest_first()) {
        bool overlap = false;
        for (const auto& rb : fs->pending_readbacks) {
            const u64 r_end = rb.dst_cpu_va + static_cast<u64>(std::max(rb.dst_stride, rb.width * rb.bpp)) * rb.height;
            if (rb.dst_cpu_va < req_end && r_end > req_start) {
                overlap = true;
                break;
            }
        }
        for (const auto& pc : fs->pending_counters) {
            if (pc.dst_cpu_va < req_end && pc.dst_cpu_va + NvnVulkanEngine::kNvnCounterReportSize > req_start) overlap = true;
        }
        if (overlap) {
            g_eng.wait_for_results(*fs);
            g_eng.drain_slot_readbacks(*fs);
        }
    }
}

// ---- Buffer ----
void nvn_buf_bld_set_defaults(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_eng.mtx);
    g_eng.buf_builders[ctx.x[0]] = NvnBufBuilder{};
}
void nvn_buf_bld_set_storage(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_eng.mtx);
    auto& b = g_eng.buf_builders[ctx.x[0]];
    b.pool_va = ctx.x[1];
    b.offset = ctx.x[2];
    b.size = ctx.x[3];
}
void nvn_buf_init(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_eng.mtx);
    const u64 buf_va = ctx.x[0];
    const auto b = g_eng.buf_builders[ctx.x[1]];
    u64 cpu = 0, gpu = 0;
    auto pit = g_eng.pools.find(b.pool_va);
    if (pit != g_eng.pools.end()) {
        cpu = pit->second.cpu_va ? (pit->second.cpu_va + b.offset) : 0;
        gpu = pit->second.gpu_va + b.offset;
    }
    mem_write<u64>(buf_va + 0, cpu);
    mem_write<u64>(buf_va + 8, gpu);
    mem_write<u64>(buf_va + 16, b.size);
    ctx.x[0] = 1;
}
void nvn_buf_map(CpuContext& ctx)      { ctx.x[0] = mem_read<u64>(ctx.x[0] + 0); }
void nvn_buf_get_addr(CpuContext& ctx) { ctx.x[0] = mem_read<u64>(ctx.x[0] + 8); }
void nvn_buf_get_size(CpuContext& ctx) { ctx.x[0] = mem_read<u64>(ctx.x[0] + 16); }

// ---- TextureBuilder & Texture ----
void nvn_tb_set_defaults(CpuContext& ctx) { std::lock_guard<std::mutex> lk(g_eng.mtx); g_eng.tex_builders[ctx.x[0]] = NvnTexBuilder{}; }
void nvn_tb_set_flags(CpuContext& ctx)    { std::lock_guard<std::mutex> lk(g_eng.mtx); g_eng.tex_builders[ctx.x[0]].flags = static_cast<u32>(ctx.x[1]); }
void nvn_tb_set_target(CpuContext& ctx)   { std::lock_guard<std::mutex> lk(g_eng.mtx); g_eng.tex_builders[ctx.x[0]].target = static_cast<u32>(ctx.x[1]); }
void nvn_tb_set_width(CpuContext& ctx)    { std::lock_guard<std::mutex> lk(g_eng.mtx); g_eng.tex_builders[ctx.x[0]].width = static_cast<u32>(ctx.x[1]); }
void nvn_tb_set_height(CpuContext& ctx)   { std::lock_guard<std::mutex> lk(g_eng.mtx); g_eng.tex_builders[ctx.x[0]].height = static_cast<u32>(ctx.x[1]); }
void nvn_tb_set_depth(CpuContext& ctx)    { std::lock_guard<std::mutex> lk(g_eng.mtx); g_eng.tex_builders[ctx.x[0]].depth = static_cast<u32>(ctx.x[1]); }
void nvn_tb_set_levels(CpuContext& ctx)   { std::lock_guard<std::mutex> lk(g_eng.mtx); g_eng.tex_builders[ctx.x[0]].levels = static_cast<u32>(ctx.x[1]); }
void nvn_tb_set_format(CpuContext& ctx)   { std::lock_guard<std::mutex> lk(g_eng.mtx); g_eng.tex_builders[ctx.x[0]].format = static_cast<u32>(ctx.x[1]); }
void nvn_tb_set_samples(CpuContext& ctx)  { std::lock_guard<std::mutex> lk(g_eng.mtx); g_eng.tex_builders[ctx.x[0]].samples = static_cast<u32>(ctx.x[1]); }
void nvn_tb_set_stride(CpuContext& ctx)   { std::lock_guard<std::mutex> lk(g_eng.mtx); g_eng.tex_builders[ctx.x[0]].stride = static_cast<u32>(ctx.x[1]); }
void nvn_tb_set_storage(CpuContext& ctx)  {
    std::lock_guard<std::mutex> lk(g_eng.mtx);
    auto& b = g_eng.tex_builders[ctx.x[0]];
    b.pool_va = ctx.x[1];
    b.pool_offset = ctx.x[2];
}
void nvn_tb_set_packaged(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_eng.mtx);
    auto& b = g_eng.tex_builders[ctx.x[0]];
    b.has_packaged = true;
    if (ctx.x[1]) std::memcpy(b.packaged_layout, g_mem_base + ctx.x[1], 8);
    if (g_eng.tex_layout_log_count < 6) {
        ++g_eng.tex_layout_log_count;
        std::fprintf(stderr, "[b2_gfx] PackagedTextureLayout #%u: %ux%u fmt=%u bytes=[%02X %02X %02X %02X %02X %02X %02X %02X]\n",
                     g_eng.tex_layout_log_count, b.width, b.height, b.format,
                     b.packaged_layout[0], b.packaged_layout[1], b.packaged_layout[2], b.packaged_layout[3],
                     b.packaged_layout[4], b.packaged_layout[5], b.packaged_layout[6], b.packaged_layout[7]);
    }
}
void nvn_tb_get_storage_size(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_eng.mtx);
    const auto b = g_eng.tex_builders[ctx.x[0]];
    if (is_linear_tex(b.flags, b.stride, b.has_packaged)) {
        const auto fi = nvn_format_info(b.format);
        const u64 row = b.stride ? b.stride : (static_cast<u64>(b.width) * std::max(1u, fi.bytes_per_block));
        ctx.x[0] = (row * std::max(1u, b.height) + 511ULL) & ~511ULL;
    } else {
        const auto lay = compute_block_linear_layout(g_eng.make_bl_params(b));
        ctx.x[0] = std::max<u64>(lay.total_size, 512ULL);
    }
}
void nvn_tb_get_storage_align(CpuContext& ctx) { ctx.x[0] = 0x200ULL; }

void nvn_tex_init(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_eng.mtx);
    g_eng.ensure_init();
    const u64 tex_va = ctx.x[0];
    const auto b = g_eng.tex_builders[ctx.x[1]];

    auto old = g_eng.textures.find(tex_va);
    if (old != g_eng.textures.end()) {
        g_eng.wait_idle();
        auto old_pt = g_eng.pool_textures.find(old->second.pool_va);
        if (old_pt != g_eng.pool_textures.end()) {
            auto& v = old_pt->second;
            v.erase(std::remove(v.begin(), v.end(), tex_va), v.end());
        }
        g_eng.destroy_texture_vk(old->second);
    }

    NvnTexture t{};
    t.tex_va = tex_va;
    t.flags = b.flags;
    t.target = b.target;
    t.width = std::max(1u, b.width);
    t.height = std::max(1u, b.height);
    t.depth = std::max(1u, b.depth);
    t.levels = std::max(1u, b.levels);
    t.samples = std::max(1u, b.samples);
    t.nvn_format = b.format;
    t.stride = b.stride;
    t.has_packaged = b.has_packaged;
    std::memcpy(t.packaged_layout, b.packaged_layout, 8);
    t.pool_va = b.pool_va;
    t.pool_offset = b.pool_offset;

    const bool linear = is_linear_tex(b.flags, b.stride, b.has_packaged);
    if (linear) {
        const auto fi = nvn_format_info(b.format);
        const u64 row = b.stride ? static_cast<u64>(b.stride) : (static_cast<u64>(t.width) * std::max(1u, fi.bytes_per_block));
        t.storage_size = std::max<u64>(row * t.height, 1ULL);
    } else {
        const auto lay = compute_block_linear_layout(g_eng.make_bl_params(b));
        t.storage_size = lay.total_size;
    }
    auto pit = g_eng.pools.find(b.pool_va);
    if (pit != g_eng.pools.end() && pit->second.cpu_va != 0) {
        t.cpu_va = pit->second.cpu_va + b.pool_offset;
        // Packaged or linear textures backed by CPU memory have initial pixel data to deswizzle & upload!
        if (b.has_packaged || linear) {
            t.dirty_cpu_upload = true;
        }
    }

    g_eng.create_texture_vk(t);
    const bool need_upload = t.dirty_cpu_upload;
    const u64 pva = t.pool_va;
    g_eng.textures[tex_va] = std::move(t);
    if (pva != 0) g_eng.pool_textures[pva].push_back(tex_va);
    if (need_upload) g_eng.dirty_tex_queue.push_back(tex_va);
    ctx.x[0] = 1;
}
void nvn_tex_finalize(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_eng.mtx);
    auto it = g_eng.textures.find(ctx.x[0]);
    if (it != g_eng.textures.end()) {
        g_eng.wait_idle();
        auto pt = g_eng.pool_textures.find(it->second.pool_va);
        if (pt != g_eng.pool_textures.end()) {
            auto& v = pt->second;
            v.erase(std::remove(v.begin(), v.end(), ctx.x[0]), v.end());
        }
        g_eng.destroy_texture_vk(it->second);
        g_eng.textures.erase(it);
    }
}
void nvn_tex_get_width(CpuContext& ctx)  { std::lock_guard<std::mutex> lk(g_eng.mtx); auto it = g_eng.textures.find(ctx.x[0]); ctx.x[0] = it != g_eng.textures.end() ? it->second.width : 1; }
void nvn_tex_get_height(CpuContext& ctx) { std::lock_guard<std::mutex> lk(g_eng.mtx); auto it = g_eng.textures.find(ctx.x[0]); ctx.x[0] = it != g_eng.textures.end() ? it->second.height : 1; }
void nvn_tex_get_depth(CpuContext& ctx)  { std::lock_guard<std::mutex> lk(g_eng.mtx); auto it = g_eng.textures.find(ctx.x[0]); ctx.x[0] = it != g_eng.textures.end() ? it->second.depth : 1; }
void nvn_tex_get_target(CpuContext& ctx) { std::lock_guard<std::mutex> lk(g_eng.mtx); auto it = g_eng.textures.find(ctx.x[0]); ctx.x[0] = it != g_eng.textures.end() ? it->second.target : 1; }
void nvn_tex_get_format(CpuContext& ctx) { std::lock_guard<std::mutex> lk(g_eng.mtx); auto it = g_eng.textures.find(ctx.x[0]); ctx.x[0] = it != g_eng.textures.end() ? it->second.nvn_format : 37; }
void nvn_tex_get_levels(CpuContext& ctx) { std::lock_guard<std::mutex> lk(g_eng.mtx); auto it = g_eng.textures.find(ctx.x[0]); ctx.x[0] = it != g_eng.textures.end() ? it->second.levels : 1; }

// ---- TextureView (stored inline in 40-byte guest struct!) ----
PackedTextureView* tv_ptr(u64 va) { return reinterpret_cast<PackedTextureView*>(g_mem_base + va); }
void nvn_tv_set_defaults(CpuContext& ctx) { tv_ptr(ctx.x[0])->set_defaults(); }
void nvn_tv_set_levels(CpuContext& ctx) {
    auto* v = tv_ptr(ctx.x[0]);
    v->flags |= 1u; v->min_level = static_cast<u32>(ctx.x[1]); v->num_levels = static_cast<u32>(ctx.x[2]);
}
void nvn_tv_set_layers(CpuContext& ctx) {
    auto* v = tv_ptr(ctx.x[0]);
    v->flags |= 2u; v->min_layer = static_cast<u32>(ctx.x[1]); v->num_layers = static_cast<u32>(ctx.x[2]);
}
void nvn_tv_set_format(CpuContext& ctx) { auto* v = tv_ptr(ctx.x[0]); v->flags |= 4u; v->format = static_cast<u32>(ctx.x[1]); }
void nvn_tv_set_target(CpuContext& ctx) { auto* v = tv_ptr(ctx.x[0]); v->flags |= 8u; v->target = static_cast<u32>(ctx.x[1]); }
void nvn_tv_set_swizzle(CpuContext& ctx) {
    auto* v = tv_ptr(ctx.x[0]);
    v->flags |= 16u;
    v->swz[0] = static_cast<u8>(ctx.x[1]); v->swz[1] = static_cast<u8>(ctx.x[2]);
    v->swz[2] = static_cast<u8>(ctx.x[3]); v->swz[3] = static_cast<u8>(ctx.x[4]);
}
void nvn_tv_set_ds_mode(CpuContext& ctx) { auto* v = tv_ptr(ctx.x[0]); v->flags |= 32u; v->ds_mode = static_cast<u32>(ctx.x[1]); }
void nvn_tv_get_levels(CpuContext& ctx) {
    const auto* v = tv_ptr(ctx.x[0]);
    if (v->flags & 1u) {
        if (ctx.x[1]) mem_write<i32>(ctx.x[1], static_cast<i32>(v->min_level));
        if (ctx.x[2]) mem_write<i32>(ctx.x[2], static_cast<i32>(v->num_levels));
        ctx.x[0] = 1;
    } else {
        ctx.x[0] = 0;
    }
}
void nvn_tv_get_target(CpuContext& ctx) {
    const auto* v = tv_ptr(ctx.x[0]);
    if (v->flags & 8u) {
        if (ctx.x[1]) mem_write<u32>(ctx.x[1], v->target);
        ctx.x[0] = 1;
    } else {
        ctx.x[0] = 0;
    }
}

// ---- SamplerBuilder, Sampler, TexturePool, SamplerPool ----
void nvn_sb_set_defaults(CpuContext& ctx) { std::lock_guard<std::mutex> lk(g_eng.mtx); g_eng.smp_builders[ctx.x[0]] = NvnSamplerBuilder{}; }
void nvn_sb_set_filter(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_eng.mtx);
    auto& s = g_eng.smp_builders[ctx.x[0]];
    s.min_filter = static_cast<u32>(ctx.x[1]);
    s.mag_filter = static_cast<u32>(ctx.x[2]);
}
void nvn_sb_set_wrap(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_eng.mtx);
    auto& s = g_eng.smp_builders[ctx.x[0]];
    s.wrap_s = static_cast<u32>(ctx.x[1]); s.wrap_t = static_cast<u32>(ctx.x[2]); s.wrap_r = static_cast<u32>(ctx.x[3]);
}
void nvn_sb_set_lod_clamp(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_eng.mtx);
    auto& s = g_eng.smp_builders[ctx.x[0]];
    s.min_lod = ctx.v[0].f32_at(0); s.max_lod = ctx.v[1].f32_at(0);
}
void nvn_sb_set_lod_bias(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_eng.mtx);
    g_eng.smp_builders[ctx.x[0]].lod_bias = ctx.v[0].f32_at(0);
}
void nvn_sb_set_max_aniso(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_eng.mtx);
    g_eng.smp_builders[ctx.x[0]].max_aniso = ctx.v[0].f32_at(0);
}
void nvn_sb_set_compare(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_eng.mtx);
    auto& s = g_eng.smp_builders[ctx.x[0]];
    s.cmp_mode = static_cast<u32>(ctx.x[1]); s.cmp_func = static_cast<u32>(ctx.x[2]);
}
void nvn_sb_set_border(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_eng.mtx);
    if (ctx.x[1]) std::memcpy(g_eng.smp_builders[ctx.x[0]].border, g_mem_base + ctx.x[1], 16);
}
void nvn_smp_init(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_eng.mtx);
    g_eng.ensure_init();
    const u64 smp_va = ctx.x[0];
    const auto b = g_eng.smp_builders[ctx.x[1]];

    auto sci = vk_init<VkSamplerCreateInfo>(VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO);
    sci.magFilter = (b.mag_filter == 0) ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
    sci.minFilter = (b.min_filter == 0 || b.min_filter == 2 || b.min_filter == 4) ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
    sci.mipmapMode = (b.min_filter == 4 || b.min_filter == 5) ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sci.addressModeU = nvn_wrap_to_vk(b.wrap_s);
    sci.addressModeV = nvn_wrap_to_vk(b.wrap_t);
    sci.addressModeW = nvn_wrap_to_vk(b.wrap_r);
    sci.mipLodBias = b.lod_bias;
    sci.anisotropyEnable = (b.max_aniso > 1.0f && g_eng.vk.features().samplerAnisotropy) ? VK_TRUE : VK_FALSE;
    sci.maxAnisotropy = std::clamp(b.max_aniso, 1.0f, g_eng.vk.limits().maxSamplerAnisotropy);
    sci.compareEnable = (b.cmp_mode != 0) ? VK_TRUE : VK_FALSE;
    sci.compareOp = nvn_compare_to_vk(b.cmp_func);
    sci.minLod = b.min_lod;
    sci.maxLod = b.max_lod;
    sci.borderColor = (b.border[0] > 0.5f) ? VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE : VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;

    NvnSampler s;
    vkCreateSampler(g_eng.vk.device(), &sci, nullptr, &s.sampler);
    s.original = sci;
    s.between_levels = sci.magFilter == VK_FILTER_LINEAR && (b.min_filter == 3 || b.min_filter == 5);
    g_eng.make_versions(s);
    g_eng.samplers[smp_va] = s;
    ctx.x[0] = 1;
}

void nvn_tex_pool_register(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_eng.mtx);
    g_eng.ensure_init();
    const u32 slot = static_cast<u32>(ctx.x[1]);
    if (slot >= kMaxBindlessTextures) {
        std::fprintf(stderr, "[b2_gfx] ERROR: texture ID %u is above the bindless limit (%u)\n", slot, kMaxBindlessTextures);
        return;
    }
    const u64 tex_va = ctx.x[2];
    const u64 view_va = ctx.x[3];

    auto it = g_eng.textures.find(tex_va);
    if (it == g_eng.textures.end() || it->second.image == VK_NULL_HANDLE) return;
    NvnTexture& t = it->second;
    const PackedTextureView* pv = view_va ? tv_ptr(view_va) : nullptr;
    VkImageViewType vtype = VK_IMAGE_VIEW_TYPE_2D;
    VkImageView iv = g_eng.create_custom_view(t, pv, true, &vtype);
    if (!iv) return;

    const u32 dst_binding = NvnVulkanEngine::binding_for_view_type(vtype);
    const u32 old_binding = g_eng.bound_tex_binding[slot];
    const bool had_old = (g_eng.bound_tex_slots[slot] != nullptr);
    if (had_old && g_eng.bound_tex_views[slot] != iv) g_eng.close_pictures();

    g_eng.bound_tex_slots[slot] = &t;
    g_eng.bound_tex_views[slot] = iv;
    g_eng.bound_tex_binding[slot] = dst_binding;
    g_eng.bound_tex_kinds[slot] = pv ? std::optional(*pv) : std::nullopt;

    VkDescriptorImageInfo ii_new{VK_NULL_HANDLE, iv, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkDescriptorImageInfo ii_old{VK_NULL_HANDLE, g_eng.dummy_view_for_binding(old_binding), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet writes[2]{};
    u32 wcnt = 0;
    if (had_old && old_binding != dst_binding) {
        writes[wcnt].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[wcnt].dstSet = g_eng.bindless_set;
        writes[wcnt].dstBinding = old_binding;
        writes[wcnt].dstArrayElement = slot;
        writes[wcnt].descriptorCount = 1;
        writes[wcnt].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        writes[wcnt].pImageInfo = &ii_old;
        ++wcnt;
    }
    writes[wcnt].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[wcnt].dstSet = g_eng.bindless_set;
    writes[wcnt].dstBinding = dst_binding;
    writes[wcnt].dstArrayElement = slot;
    writes[wcnt].descriptorCount = 1;
    writes[wcnt].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    writes[wcnt].pImageInfo = &ii_new;
    ++wcnt;
    vkUpdateDescriptorSets(g_eng.vk.device(), wcnt, writes, 0, nullptr);
}

void nvn_smp_pool_register(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_eng.mtx);
    g_eng.ensure_init();
    const u32 slot = static_cast<u32>(ctx.x[1]);
    if (slot >= kMaxBindlessSamplers) {
        std::fprintf(stderr, "[b2_gfx] ERROR: sampler ID %u is above the bindless limit (%u)\n", slot, kMaxBindlessSamplers);
        return;
    }
    const u64 smp_va = ctx.x[2];

    auto it = g_eng.samplers.find(smp_va);
    if (it == g_eng.samplers.end() || it->second.sampler == VK_NULL_HANDLE) return;
    if (g_eng.bound_smp_slots[slot] != g_eng.dummy_sampler && g_eng.bound_smp_slots[slot] != it->second.sampler) g_eng.close_pictures();
    g_eng.bound_smp_slots[slot] = it->second.sampler;
    g_eng.sharp_slots[slot] = it->second.slot_of_sharp();
    g_eng.smooth_slots[slot] = it->second.smooth_slot;
    g_eng.write_sampler_slot(slot, it->second.sampler);
}

// ---- Program ----
void nvn_prog_set_shaders(CpuContext& ctx) {
    g_eng.shader_count.fetch_add(1, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lk(g_eng.mtx);
    const u64 prog_va = ctx.x[0];
    const u32 count = static_cast<u32>(ctx.x[1]);
    const u64 arr_va = ctx.x[2];

    NvnProgram prog{};
    prog.prog_va = prog_va;
    for (u32 i = 0; i < count && i < 6 && arr_va != 0; ++i) {
        const u64 gpu_data = mem_read<u64>(arr_va + i * 16ULL + 0);
        const u64 ctrl_va = mem_read<u64>(arr_va + i * 16ULL + 8);
        NvnProgramStage st{};
        st.gpu_data = gpu_data;
        st.ctrl_va = ctrl_va;
        // Detect stage from SPH header right now
        if (ctrl_va >= 0x10000ULL && gpu_data >= 0x10000ULL) {
            u32 sph_off = 0, sph0 = 0;
            std::memcpy(&sph_off, g_mem_base + ctrl_va + 0x708, 4);
            std::memcpy(&sph0, g_mem_base + gpu_data + sph_off, 4);
            const u32 sc = (sph0 >> 10) & 0xFu;
            if (sc == 1) st.stage = MaxwellStage::Vertex;
            else if (sc == 5) st.stage = MaxwellStage::Fragment;
        }
        prog.stages.push_back(std::move(st));
    }
    g_eng.compile_ahead(prog);
    g_eng.programs[prog_va] = std::move(prog);
    ctx.x[0] = 1;
}

// ---- Window & Queue ----
void nvn_wb_set_defaults(CpuContext& ctx) { std::lock_guard<std::mutex> lk(g_eng.mtx); g_eng.win_builders[ctx.x[0]] = NvnWindow{}; }
void nvn_wb_set_interval(CpuContext& ctx) { std::lock_guard<std::mutex> lk(g_eng.mtx); g_eng.win_builders[ctx.x[0]].present_interval = static_cast<u32>(ctx.x[1]); }
void nvn_wb_set_textures(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_eng.mtx);
    auto& w = g_eng.win_builders[ctx.x[0]];
    const u32 cnt = static_cast<u32>(ctx.x[1]);
    const u64 arr = ctx.x[2];
    w.textures.clear();
    for (u32 i = 0; i < cnt && i < 8 && arr != 0; ++i) {
        w.textures.push_back(mem_read<u64>(arr + i * 8ULL));
    }
}
void nvn_win_init(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_eng.mtx);
    auto w = g_eng.win_builders[ctx.x[1]];
    w.win_va = ctx.x[0];
    w.next_acquire_idx = 0;
    g_eng.windows[ctx.x[0]] = std::move(w);
    ctx.x[0] = 1;
}
void nvn_win_get_interval(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_eng.mtx);
    auto it = g_eng.windows.find(ctx.x[0]);
    ctx.x[0] = (it != g_eng.windows.end()) ? it->second.present_interval : 1;
}
void nvn_win_set_interval(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_eng.mtx);
    auto it = g_eng.windows.find(ctx.x[0]);
    if (it != g_eng.windows.end()) it->second.present_interval = static_cast<u32>(ctx.x[1]);
}
void nvn_win_acquire_tex(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_eng.mtx);
    u32 idx = 0;
    auto it = g_eng.windows.find(ctx.x[0]);
    if (it != g_eng.windows.end() && !it->second.textures.empty()) {
        idx = it->second.next_acquire_idx;
        it->second.next_acquire_idx = (idx + 1u) % static_cast<u32>(it->second.textures.size());
    }
    if (ctx.x[2]) mem_write<i32>(ctx.x[2], static_cast<i32>(idx));
    ctx.x[0] = 0;  // NVN_WINDOW_ACQUIRE_TEXTURE_RESULT_SUCCESS
}
void nvn_queue_submit(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_eng.mtx);
    const u32 cnt = static_cast<u32>(ctx.x[1]);
    const u64 arr = ctx.x[2];
    std::vector<u64> hs;
    hs.reserve(cnt);
    for (u32 i = 0; i < cnt && arr != 0; ++i) hs.push_back(mem_read<u64>(arr + i * 8ULL));
    g_eng.submit_commands(cnt, hs.data());
    ++g_eng.submissions;
    g_eng.last_handles = std::move(hs);
}
void nvn_queue_present(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_eng.mtx);
    g_eng.present_texture(ctx.x[1], static_cast<u32>(ctx.x[2]));
}
void nvn_queue_finish(CpuContext&) {
    std::lock_guard<std::mutex> lk(g_eng.mtx);
    if (!g_eng.initialized) return;
    g_eng.wait_idle();
    for (auto* fs : g_eng.slots_oldest_first()) g_eng.drain_slot_readbacks(*fs);
}
void nvn_queue_fence_sync(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_eng.mtx);
    g_eng.syncs[ctx.x[1]] = g_eng.last_submit;
}
void nvn_sync_wait(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_eng.mtx);
    const auto it = g_eng.syncs.find(ctx.x[0]);
    const u64 timeout_ns = ctx.x[1];
    ctx.x[0] = 0;  // NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED
    if (!g_eng.initialized || it == g_eng.syncs.end()) return;
    const auto& slot = g_eng.frame_slots[it->second.slot];
    // A different serial means that the slot was reused since: submit_commands already waited for this submission
    if (slot.submit_serial == it->second.serial && !g_eng.is_finished(slot)) {
        const VkResult r = g_eng.wait_for(slot, timeout_ns);
        ctx.x[0] = (r == VK_SUCCESS) ? 1 : (r == VK_TIMEOUT) ? 2 : 3;  // CONDITION_SATISFIED : TIMEOUT_EXPIRED : FAILED
        if (r != VK_SUCCESS) return;
    }
    // The GPU has finished everything up to the sync, so the game may now read the results from memory
    for (auto* fs : g_eng.slots_oldest_first()) {
        if (fs->submit_serial <= it->second.serial) g_eng.drain_slot_readbacks(*fs);
    }
}

// ---- Inline POD State Object Builders ----
void nvn_vas_set_defaults(CpuContext& ctx) { reinterpret_cast<PackedVertexAttrib*>(g_mem_base + ctx.x[0])->set_defaults(); }
void nvn_vas_set_format(CpuContext& ctx)   { reinterpret_cast<PackedVertexAttrib*>(g_mem_base + ctx.x[0])->set_format(static_cast<u32>(ctx.x[1]), static_cast<u32>(ctx.x[2])); }
void nvn_vas_set_stream(CpuContext& ctx)   { reinterpret_cast<PackedVertexAttrib*>(g_mem_base + ctx.x[0])->set_stream(static_cast<u32>(ctx.x[1])); }

void nvn_vss_set_defaults(CpuContext& ctx) { *reinterpret_cast<PackedVertexStream*>(g_mem_base + ctx.x[0]) = PackedVertexStream{}; }
void nvn_vss_set_stride(CpuContext& ctx)   { reinterpret_cast<PackedVertexStream*>(g_mem_base + ctx.x[0])->stride = static_cast<u32>(ctx.x[1]); }
void nvn_vss_set_divisor(CpuContext& ctx)  { reinterpret_cast<PackedVertexStream*>(g_mem_base + ctx.x[0])->divisor = static_cast<u32>(ctx.x[1]); }

void nvn_bs_set_defaults(CpuContext& ctx)  { reinterpret_cast<PackedBlendState*>(g_mem_base + ctx.x[0])->set_defaults(); }
void nvn_bs_set_target(CpuContext& ctx)    { reinterpret_cast<PackedBlendState*>(g_mem_base + ctx.x[0])->target = static_cast<u8>(ctx.x[1]); }
void nvn_bs_set_func(CpuContext& ctx) {
    auto* b = reinterpret_cast<PackedBlendState*>(g_mem_base + ctx.x[0]);
    b->src_c = static_cast<u8>(ctx.x[1]); b->dst_c = static_cast<u8>(ctx.x[2]);
    b->src_a = static_cast<u8>(ctx.x[3]); b->dst_a = static_cast<u8>(ctx.x[4]);
}
void nvn_bs_set_eq(CpuContext& ctx) {
    auto* b = reinterpret_cast<PackedBlendState*>(g_mem_base + ctx.x[0]);
    b->eq_c = static_cast<u8>(ctx.x[1]); b->eq_a = static_cast<u8>(ctx.x[2]);
}

void nvn_cs_set_defaults(CpuContext& ctx) { reinterpret_cast<PackedColorState*>(g_mem_base + ctx.x[0])->set_defaults(); }
void nvn_cs_set_blend_en(CpuContext& ctx) {
    auto* c = reinterpret_cast<PackedColorState*>(g_mem_base + ctx.x[0]);
    const u32 idx = static_cast<u32>(ctx.x[1]);
    if (idx < 8) {
        if (ctx.x[2]) c->blend_enables |= static_cast<u8>(1u << idx);
        else c->blend_enables &= static_cast<u8>(~(1u << idx));
    }
}
void nvn_cs_set_alpha_test(CpuContext& ctx) { reinterpret_cast<PackedColorState*>(g_mem_base + ctx.x[0])->alpha_func = static_cast<u8>(ctx.x[1]); }

void nvn_cms_set_defaults(CpuContext& ctx) { reinterpret_cast<PackedChannelMask*>(g_mem_base + ctx.x[0])->set_defaults(); }
void nvn_cms_set_mask(CpuContext& ctx) {
    reinterpret_cast<PackedChannelMask*>(g_mem_base + ctx.x[0])->set(
        static_cast<u32>(ctx.x[1]), ctx.x[2] != 0, ctx.x[3] != 0, ctx.x[4] != 0, ctx.x[5] != 0);
}

void nvn_dss_set_defaults(CpuContext& ctx)     { reinterpret_cast<PackedDepthStencil*>(g_mem_base + ctx.x[0])->set_defaults(); }
void nvn_dss_set_depth_test(CpuContext& ctx)   { reinterpret_cast<PackedDepthStencil*>(g_mem_base + ctx.x[0])->set_depth_test(ctx.x[1] != 0); }
void nvn_dss_set_depth_write(CpuContext& ctx)  { reinterpret_cast<PackedDepthStencil*>(g_mem_base + ctx.x[0])->set_depth_write(ctx.x[1] != 0); }
void nvn_dss_set_depth_func(CpuContext& ctx)   { reinterpret_cast<PackedDepthStencil*>(g_mem_base + ctx.x[0])->set_depth_func(static_cast<u32>(ctx.x[1])); }
void nvn_dss_set_stencil_test(CpuContext& ctx) { reinterpret_cast<PackedDepthStencil*>(g_mem_base + ctx.x[0])->set_stencil_test(ctx.x[1] != 0); }
void nvn_dss_set_stencil_func(CpuContext& ctx) { reinterpret_cast<PackedDepthStencil*>(g_mem_base + ctx.x[0])->set_stencil_func(static_cast<u32>(ctx.x[1]), static_cast<u32>(ctx.x[2])); }
void nvn_dss_set_stencil_op(CpuContext& ctx)   { reinterpret_cast<PackedDepthStencil*>(g_mem_base + ctx.x[0])->set_stencil_op(static_cast<u32>(ctx.x[1]), static_cast<u32>(ctx.x[2]), static_cast<u32>(ctx.x[3]), static_cast<u32>(ctx.x[4])); }

void nvn_ps_set_defaults(CpuContext& ctx) { reinterpret_cast<PackedPolygonState*>(g_mem_base + ctx.x[0])->set_defaults(); }
void nvn_ps_set_cull(CpuContext& ctx)     { reinterpret_cast<PackedPolygonState*>(g_mem_base + ctx.x[0])->cull_face = static_cast<u8>(ctx.x[1]); }
void nvn_ps_set_front(CpuContext& ctx)    { reinterpret_cast<PackedPolygonState*>(g_mem_base + ctx.x[0])->front_face = static_cast<u8>(ctx.x[1]); }
void nvn_ps_set_mode(CpuContext& ctx)     { reinterpret_cast<PackedPolygonState*>(g_mem_base + ctx.x[0])->polygon_mode = static_cast<u8>(ctx.x[1]); }
void nvn_ps_set_offset(CpuContext& ctx)   { reinterpret_cast<PackedPolygonState*>(g_mem_base + ctx.x[0])->offset_enables = static_cast<u8>(ctx.x[1]); }

void nvn_ms_set_defaults(CpuContext& ctx) { reinterpret_cast<PackedMultisample*>(g_mem_base + ctx.x[0])->set_defaults(); }
void nvn_ms_set_enable(CpuContext& ctx)   { reinterpret_cast<PackedMultisample*>(g_mem_base + ctx.x[0])->ms_enable = static_cast<u32>(ctx.x[1]); }
void nvn_ms_set_samples(CpuContext& ctx)  { reinterpret_cast<PackedMultisample*>(g_mem_base + ctx.x[0])->samples = static_cast<u32>(ctx.x[1]); }
void nvn_ms_set_a2c(CpuContext& ctx)      { reinterpret_cast<PackedMultisample*>(g_mem_base + ctx.x[0])->a2c_enable = static_cast<u32>(ctx.x[1]); }

// ---- CommandBuffer Recording (Lock-Free Parallel Per-CommandBuffer, 56B POD!) ----
void nvn_cb_begin(CpuContext& ctx) {
    auto* cb = g_eng.get_cmd_buf(ctx.x[0]);
    cb->list.clear();
    cb->recording = true;
}
void nvn_cb_end(CpuContext& ctx) {
    auto* cb = g_eng.get_cmd_buf(ctx.x[0]);
    cb->recording = false;
    std::lock_guard<std::mutex> lk(g_eng.mtx);
    const u64 h = g_eng.next_cmd_handle++;
    g_eng.submitted_handles[h] = std::move(cb->list);
    cb->list.clear();
    cb->list.cmds.reserve(8192);
    cb->list.vas_pool.reserve(4096);
    cb->list.vss_pool.reserve(4096);
    ctx.x[0] = h;
}
void nvn_cb_set_rts(CpuContext& ctx) {
    auto* cb = g_eng.get_cmd_buf(ctx.x[0]);
    RtPayload rp{};
    const u32 cnt = std::min<u32>(static_cast<u32>(ctx.x[1]), 8u);
    const u64 colors_va = ctx.x[2];
    const u64 views_va = ctx.x[3];
    for (u32 i = 0; i < cnt; ++i) {
        rp.rt_tex[i] = colors_va ? mem_read<u64>(colors_va + i * 8ULL) : 0;
        const u64 vva = views_va ? mem_read<u64>(views_va + i * 8ULL) : 0;
        if (vva) { rp.rt_views[i] = *tv_ptr(vva); rp.rt_has_view[i] = true; }
    }
    rp.ds_tex = ctx.x[4];
    if (ctx.x[5]) { rp.ds_view = *tv_ptr(ctx.x[5]); rp.ds_has_view = true; }
    const u32 idx = static_cast<u32>(cb->list.rt_payloads.size());
    cb->list.rt_payloads.push_back(rp);
    RecordedCmd c{};
    c.kind = CmdKind::SetRenderTargets; c.u0 = cnt; c.extra = idx;
    cb->list.cmds.push_back(c);
}
void nvn_cb_bind_prog(CpuContext& ctx) {
    auto* cb = g_eng.get_cmd_buf(ctx.x[0]);
    RecordedCmd c{}; c.kind = CmdKind::BindProgram; c.a0 = ctx.x[1]; c.u0 = static_cast<u32>(ctx.x[2]);
    cb->list.cmds.push_back(c);
}
void nvn_cb_bind_ubo(CpuContext& ctx) {
    auto* cb = g_eng.get_cmd_buf(ctx.x[0]);
    RecordedCmd c{}; c.kind = CmdKind::BindUniformBuffer;
    c.u0 = static_cast<u32>(ctx.x[1]); c.u1 = static_cast<u32>(ctx.x[2]);
    c.a0 = ctx.x[3]; c.a1 = ctx.x[4];
    cb->list.cmds.push_back(c);
}
void nvn_cb_bind_tex(CpuContext& ctx) {
    auto* cb = g_eng.get_cmd_buf(ctx.x[0]);
    RecordedCmd c{}; c.kind = CmdKind::BindTexture;
    c.u0 = static_cast<u32>(ctx.x[1]); c.u1 = static_cast<u32>(ctx.x[2]); c.a0 = ctx.x[3];
    cb->list.cmds.push_back(c);
}
void nvn_cb_bind_vb(CpuContext& ctx) {
    auto* cb = g_eng.get_cmd_buf(ctx.x[0]);
    RecordedCmd c{}; c.kind = CmdKind::BindVertexBuffer;
    c.u0 = static_cast<u32>(ctx.x[1]); c.a0 = ctx.x[2]; c.a1 = ctx.x[3];
    cb->list.cmds.push_back(c);
}
void nvn_cb_bind_vas(CpuContext& ctx) {
    auto* cb = g_eng.get_cmd_buf(ctx.x[0]);
    const u32 cnt = std::min<u32>(static_cast<u32>(ctx.x[1]), 16u);
    const u32 off = static_cast<u32>(cb->list.vas_pool.size());
    if (ctx.x[2] && cnt > 0) {
        cb->list.vas_pool.resize(off + cnt);
        std::memcpy(cb->list.vas_pool.data() + off, g_mem_base + ctx.x[2], cnt * sizeof(PackedVertexAttrib));
    }
    RecordedCmd c{}; c.kind = CmdKind::BindVertexAttribState; c.u0 = off; c.u1 = cnt;
    cb->list.cmds.push_back(c);
}
void nvn_cb_bind_vss(CpuContext& ctx) {
    auto* cb = g_eng.get_cmd_buf(ctx.x[0]);
    const u32 cnt = std::min<u32>(static_cast<u32>(ctx.x[1]), 16u);
    const u32 off = static_cast<u32>(cb->list.vss_pool.size());
    if (ctx.x[2] && cnt > 0) {
        cb->list.vss_pool.resize(off + cnt);
        std::memcpy(cb->list.vss_pool.data() + off, g_mem_base + ctx.x[2], cnt * sizeof(PackedVertexStream));
    }
    RecordedCmd c{}; c.kind = CmdKind::BindVertexStreamState; c.u0 = off; c.u1 = cnt;
    cb->list.cmds.push_back(c);
}
void nvn_cb_bind_bs(CpuContext& ctx)  { auto* cb = g_eng.get_cmd_buf(ctx.x[0]); RecordedCmd c{}; c.kind = CmdKind::BindBlendState; if (ctx.x[1]) std::memcpy(&c.a0, g_mem_base + ctx.x[1], 8); cb->list.cmds.push_back(c); }
void nvn_cb_bind_cs(CpuContext& ctx)  { auto* cb = g_eng.get_cmd_buf(ctx.x[0]); RecordedCmd c{}; c.kind = CmdKind::BindColorState; if (ctx.x[1]) std::memcpy(&c.u0, g_mem_base + ctx.x[1], 4); cb->list.cmds.push_back(c); }
void nvn_cb_bind_cms(CpuContext& ctx) { auto* cb = g_eng.get_cmd_buf(ctx.x[0]); RecordedCmd c{}; c.kind = CmdKind::BindChannelMaskState; if (ctx.x[1]) std::memcpy(&c.u0, g_mem_base + ctx.x[1], 4); cb->list.cmds.push_back(c); }
void nvn_cb_bind_dss(CpuContext& ctx) { auto* cb = g_eng.get_cmd_buf(ctx.x[0]); RecordedCmd c{}; c.kind = CmdKind::BindDepthStencilState; if (ctx.x[1]) std::memcpy(&c.a0, g_mem_base + ctx.x[1], 8); cb->list.cmds.push_back(c); }
void nvn_cb_bind_ps(CpuContext& ctx)  { auto* cb = g_eng.get_cmd_buf(ctx.x[0]); RecordedCmd c{}; c.kind = CmdKind::BindPolygonState; if (ctx.x[1]) std::memcpy(&c.u0, g_mem_base + ctx.x[1], 4); cb->list.cmds.push_back(c); }
void nvn_cb_bind_ms(CpuContext& ctx)  {
    auto* cb = g_eng.get_cmd_buf(ctx.x[0]);
    RecordedCmd c{}; c.kind = CmdKind::BindMultisampleState;
    if (ctx.x[1]) {
        PackedMultisample ms{};
        std::memcpy(&ms, g_mem_base + ctx.x[1], 12);
        c.u0 = ms.samples; c.u1 = ms.ms_enable; c.u2 = ms.a2c_enable;
    }
    cb->list.cmds.push_back(c);
}

void nvn_cb_set_viewport(CpuContext& ctx) {
    auto* cb = g_eng.get_cmd_buf(ctx.x[0]);
    RecordedCmd c{}; c.kind = CmdKind::SetViewport;
    c.f[0] = static_cast<float>(static_cast<i32>(ctx.x[1])); c.f[1] = static_cast<float>(static_cast<i32>(ctx.x[2]));
    c.f[2] = static_cast<float>(static_cast<i32>(ctx.x[3])); c.f[3] = static_cast<float>(static_cast<i32>(ctx.x[4]));
    cb->list.cmds.push_back(c);
}
void nvn_cb_set_viewports(CpuContext& ctx) {
    if (ctx.x[1] == 0 && ctx.x[2] > 0 && ctx.x[3]) {
        auto* cb = g_eng.get_cmd_buf(ctx.x[0]);
        RecordedCmd c{}; c.kind = CmdKind::SetViewport;
        std::memcpy(c.f, g_mem_base + ctx.x[3], 16);
        cb->list.cmds.push_back(c);
    }
}
void nvn_cb_set_scissor(CpuContext& ctx) {
    auto* cb = g_eng.get_cmd_buf(ctx.x[0]);
    RecordedCmd c{}; c.kind = CmdKind::SetScissor;
    c.i[0] = static_cast<i32>(ctx.x[1]); c.i[1] = static_cast<i32>(ctx.x[2]);
    c.i[2] = static_cast<i32>(ctx.x[3]); c.i[3] = static_cast<i32>(ctx.x[4]);
    cb->list.cmds.push_back(c);
}
void nvn_cb_set_scissors(CpuContext& ctx) {
    if (ctx.x[1] == 0 && ctx.x[2] > 0 && ctx.x[3]) {
        auto* cb = g_eng.get_cmd_buf(ctx.x[0]);
        RecordedCmd c{}; c.kind = CmdKind::SetScissor;
        std::memcpy(c.i, g_mem_base + ctx.x[3], 16);
        cb->list.cmds.push_back(c);
    }
}
void nvn_cb_set_depth_range(CpuContext& ctx) {
    auto* cb = g_eng.get_cmd_buf(ctx.x[0]);
    RecordedCmd c{}; c.kind = CmdKind::SetDepthRange;
    c.f[0] = ctx.v[0].f32_at(0); c.f[1] = ctx.v[1].f32_at(0);
    cb->list.cmds.push_back(c);
}
void nvn_cb_set_depth_bounds(CpuContext& ctx) {
    auto* cb = g_eng.get_cmd_buf(ctx.x[0]);
    RecordedCmd c{}; c.kind = CmdKind::SetDepthBounds;
    c.u0 = static_cast<u32>(ctx.x[1]); c.f[0] = ctx.v[0].f32_at(0); c.f[1] = ctx.v[1].f32_at(0);
    cb->list.cmds.push_back(c);
}
void nvn_cb_set_blend_color(CpuContext& ctx) {
    auto* cb = g_eng.get_cmd_buf(ctx.x[0]);
    RecordedCmd c{}; c.kind = CmdKind::SetBlendColor;
    if (ctx.x[1]) std::memcpy(c.f, g_mem_base + ctx.x[1], 16);
    cb->list.cmds.push_back(c);
}
void nvn_cb_set_alpha_ref(CpuContext& ctx) {
    auto* cb = g_eng.get_cmd_buf(ctx.x[0]);
    RecordedCmd c{}; c.kind = CmdKind::SetAlphaRef;
    c.f[0] = ctx.v[0].f32_at(0);
    cb->list.cmds.push_back(c);
}
void nvn_cb_set_stencil_ref(CpuContext& ctx)   { auto* cb = g_eng.get_cmd_buf(ctx.x[0]); RecordedCmd c{}; c.kind = CmdKind::SetStencilRef; c.u0 = static_cast<u32>(ctx.x[1]); c.u1 = static_cast<u32>(ctx.x[2]); cb->list.cmds.push_back(c); }
void nvn_cb_set_stencil_mask(CpuContext& ctx)  { auto* cb = g_eng.get_cmd_buf(ctx.x[0]); RecordedCmd c{}; c.kind = CmdKind::SetStencilMask; c.u0 = static_cast<u32>(ctx.x[1]); c.u1 = static_cast<u32>(ctx.x[2]); cb->list.cmds.push_back(c); }
void nvn_cb_set_stencil_vmask(CpuContext& ctx) { auto* cb = g_eng.get_cmd_buf(ctx.x[0]); RecordedCmd c{}; c.kind = CmdKind::SetStencilValueMask; c.u0 = static_cast<u32>(ctx.x[1]); c.u1 = static_cast<u32>(ctx.x[2]); cb->list.cmds.push_back(c); }
void nvn_cb_set_poly_offset(CpuContext& ctx) {
    auto* cb = g_eng.get_cmd_buf(ctx.x[0]);
    RecordedCmd c{}; c.kind = CmdKind::SetPolygonOffsetClamp;
    c.f[0] = ctx.v[0].f32_at(0); c.f[1] = ctx.v[1].f32_at(0); c.f[2] = ctx.v[2].f32_at(0);
    cb->list.cmds.push_back(c);
}
void nvn_cb_set_rast_discard(CpuContext& ctx) {
    auto* cb = g_eng.get_cmd_buf(ctx.x[0]);
    RecordedCmd c{}; c.kind = CmdKind::SetRasterizerDiscard; c.u0 = static_cast<u32>(ctx.x[1]);
    cb->list.cmds.push_back(c);
}
void nvn_cb_set_depth_clamp(CpuContext& ctx) {
    auto* cb = g_eng.get_cmd_buf(ctx.x[0]);
    RecordedCmd c{}; c.kind = CmdKind::SetDepthClamp; c.u0 = static_cast<u32>(ctx.x[1]) & 0xFFu;
    cb->list.cmds.push_back(c);
}
void nvn_cb_reset_counter(CpuContext& ctx) {
    auto* cb = g_eng.get_cmd_buf(ctx.x[0]);
    RecordedCmd c{}; c.kind = CmdKind::ResetCounter; c.u0 = static_cast<u32>(ctx.x[1]);
    cb->list.cmds.push_back(c);
}
void nvn_cb_report_counter(CpuContext& ctx) {
    auto* cb = g_eng.get_cmd_buf(ctx.x[0]);
    RecordedCmd c{}; c.kind = CmdKind::ReportCounter; c.u0 = static_cast<u32>(ctx.x[1]); c.a0 = ctx.x[2];
    cb->list.cmds.push_back(c);
}
void nvn_cb_clear_tex(CpuContext& ctx) {
    auto* cb = g_eng.get_cmd_buf(ctx.x[0]);
    RecordedCmd c{}; c.kind = CmdKind::ClearTexture;
    c.a0 = ctx.x[1];
    c.extra = 0xFFFFFFFFu;
    if (ctx.x[2]) {
        CopyPayload cp{}; cp.v0 = *tv_ptr(ctx.x[2]); cp.has_v0 = true;
        c.extra = static_cast<u32>(cb->list.copy_payloads.size());
        cb->list.copy_payloads.push_back(cp);
    }
    if (ctx.x[4]) std::memcpy(c.f, g_mem_base + ctx.x[4], 16);
    c.u0 = static_cast<u32>(ctx.x[5]);
    cb->list.cmds.push_back(c);
}
void nvn_cb_clear_color(CpuContext& ctx) {
    auto* cb = g_eng.get_cmd_buf(ctx.x[0]);
    RecordedCmd c{}; c.kind = CmdKind::ClearColor;
    c.u0 = static_cast<u32>(ctx.x[1]);
    if (ctx.x[2]) std::memcpy(c.f, g_mem_base + ctx.x[2], 16);
    cb->list.cmds.push_back(c);
}
void nvn_cb_clear_ds(CpuContext& ctx) {
    auto* cb = g_eng.get_cmd_buf(ctx.x[0]);
    RecordedCmd c{}; c.kind = CmdKind::ClearDepthStencil;
    c.f[0] = ctx.v[0].f32_at(0);  // AArch64 ABI: float depth in s0!
    c.u0 = static_cast<u32>(ctx.x[1]);  // depthMask
    c.u1 = static_cast<u32>(ctx.x[2]);  // stencilValue
    c.u2 = static_cast<u32>(ctx.x[3]);  // stencilMask
    cb->list.cmds.push_back(c);
}
void nvn_cb_copy_t2t(CpuContext& ctx) {
    auto* cb = g_eng.get_cmd_buf(ctx.x[0]);
    CopyPayload cp{};
    if (ctx.x[2]) { cp.v0 = *tv_ptr(ctx.x[2]); cp.has_v0 = true; }
    if (ctx.x[3]) { std::memcpy(&cp.r0, g_mem_base + ctx.x[3], 24); cp.r0.valid = true; }
    if (ctx.x[5]) { cp.v1 = *tv_ptr(ctx.x[5]); cp.has_v1 = true; }
    if (ctx.x[6]) { std::memcpy(&cp.r1, g_mem_base + ctx.x[6], 24); cp.r1.valid = true; }
    const u32 idx = static_cast<u32>(cb->list.copy_payloads.size());
    cb->list.copy_payloads.push_back(cp);
    RecordedCmd c{}; c.kind = CmdKind::CopyTextureToTexture;
    c.a0 = ctx.x[1]; c.a1 = ctx.x[4]; c.u0 = static_cast<u32>(ctx.x[7]); c.extra = idx;
    cb->list.cmds.push_back(c);
}
void nvn_cb_downsample(CpuContext& ctx) {
    auto* cb = g_eng.get_cmd_buf(ctx.x[0]);
    RecordedCmd c{}; c.kind = CmdKind::Downsample;
    c.a0 = ctx.x[1]; c.a1 = ctx.x[2]; c.u0 = 1; c.extra = 0xFFFFFFFFu;
    cb->list.cmds.push_back(c);
}
void nvn_cb_barrier(CpuContext& ctx) {
    auto* cb = g_eng.get_cmd_buf(ctx.x[0]);
    RecordedCmd c{}; c.kind = CmdKind::Barrier; c.u0 = static_cast<u32>(ctx.x[1]);
    cb->list.cmds.push_back(c);
}
void nvn_cb_draw_arrays(CpuContext& ctx) {
    auto* cb = g_eng.get_cmd_buf(ctx.x[0]);
    RecordedCmd c{}; c.kind = CmdKind::DrawArrays;
    c.u0 = static_cast<u32>(ctx.x[1]); c.u1 = static_cast<u32>(ctx.x[2]); c.u2 = static_cast<u32>(ctx.x[3]);
    cb->list.cmds.push_back(c);
}
void nvn_cb_draw_elements(CpuContext& ctx) {
    auto* cb = g_eng.get_cmd_buf(ctx.x[0]);
    RecordedCmd c{}; c.kind = CmdKind::DrawElementsBaseVertex;
    c.u0 = static_cast<u32>(ctx.x[1]); c.u1 = static_cast<u32>(ctx.x[2]); c.u2 = static_cast<u32>(ctx.x[3]);
    c.a0 = ctx.x[4]; c.i[0] = 0;
    cb->list.cmds.push_back(c);
}
void nvn_cb_draw_elements_base(CpuContext& ctx) {
    auto* cb = g_eng.get_cmd_buf(ctx.x[0]);
    RecordedCmd c{}; c.kind = CmdKind::DrawElementsBaseVertex;
    c.u0 = static_cast<u32>(ctx.x[1]); c.u1 = static_cast<u32>(ctx.x[2]); c.u2 = static_cast<u32>(ctx.x[3]);
    c.a0 = ctx.x[4]; c.i[0] = static_cast<i32>(ctx.x[5]);
    cb->list.cmds.push_back(c);
}

}  // namespace

NvnBackendConfig& nvn_config() { return g_cfg; }
void nvn_shutdown() { g_eng.shutdown(); }
u64 nvn_get_frame_count() { return g_eng.frame_count.load(std::memory_order_relaxed); }
u64 nvn_get_draw_count()  { return g_eng.draw_count.load(std::memory_order_relaxed); }
u64 nvn_get_shader_count(){ return g_eng.shader_count.load(std::memory_order_relaxed); }

NvnHleFn nvn_resolve_proc(const std::string& name) {
    static const std::unordered_map<std::string, NvnHleFn> kTable = {
        {"nvnDeviceInitialize", &nvn_device_initialize},
        {"nvnDeviceSetWindowOriginMode", &nvn_device_set_window_origin_mode},
        {"nvnDeviceSetDepthMode", &nvn_device_set_depth_mode},
        {"nvnDeviceGetTextureHandle", &nvn_device_get_texture_handle},
        {"nvnDeviceFinalizeCommandHandle", &nvn_device_finalize_cmd_handle},

        {"nvnMemoryPoolBuilderSetDefaults", &nvn_mp_bld_set_defaults},
        {"nvnMemoryPoolBuilderSetFlags", &nvn_mp_bld_set_flags},
        {"nvnMemoryPoolBuilderSetStorage", &nvn_mp_bld_set_storage},
        {"nvnMemoryPoolInitialize", &nvn_mp_init},
        {"nvnMemoryPoolFinalize", &nvn_mp_finalize},
        {"nvnMemoryPoolMap", &nvn_mp_map},
        {"nvnMemoryPoolGetSize", &nvn_mp_get_size},
        {"nvnMemoryPoolGetFlags", &nvn_mp_get_flags},
        {"nvnMemoryPoolGetBufferAddress", &nvn_mp_get_buf_addr},
        {"nvnMemoryPoolFlushMappedRange", &nvn_mp_flush_range},
        {"nvnMemoryPoolInvalidateMappedRange", &nvn_mp_invalidate_range},

        {"nvnBufferBuilderSetDefaults", &nvn_buf_bld_set_defaults},
        {"nvnBufferBuilderSetStorage", &nvn_buf_bld_set_storage},
        {"nvnBufferInitialize", &nvn_buf_init},
        {"nvnBufferMap", &nvn_buf_map},
        {"nvnBufferGetAddress", &nvn_buf_get_addr},
        {"nvnBufferGetSize", &nvn_buf_get_size},

        {"nvnTextureBuilderSetDefaults", &nvn_tb_set_defaults},
        {"nvnTextureBuilderSetFlags", &nvn_tb_set_flags},
        {"nvnTextureBuilderSetTarget", &nvn_tb_set_target},
        {"nvnTextureBuilderSetWidth", &nvn_tb_set_width},
        {"nvnTextureBuilderSetHeight", &nvn_tb_set_height},
        {"nvnTextureBuilderSetDepth", &nvn_tb_set_depth},
        {"nvnTextureBuilderSetLevels", &nvn_tb_set_levels},
        {"nvnTextureBuilderSetFormat", &nvn_tb_set_format},
        {"nvnTextureBuilderSetSamples", &nvn_tb_set_samples},
        {"nvnTextureBuilderSetStride", &nvn_tb_set_stride},
        {"nvnTextureBuilderSetStorage", &nvn_tb_set_storage},
        {"nvnTextureBuilderSetPackagedTextureLayout", &nvn_tb_set_packaged},
        {"nvnTextureBuilderGetStorageSize", &nvn_tb_get_storage_size},
        {"nvnTextureBuilderGetStorageAlignment", &nvn_tb_get_storage_align},
        {"nvnTextureInitialize", &nvn_tex_init},
        {"nvnTextureFinalize", &nvn_tex_finalize},
        {"nvnTextureGetWidth", &nvn_tex_get_width},
        {"nvnTextureGetHeight", &nvn_tex_get_height},
        {"nvnTextureGetDepth", &nvn_tex_get_depth},
        {"nvnTextureGetTarget", &nvn_tex_get_target},
        {"nvnTextureGetFormat", &nvn_tex_get_format},
        {"nvnTextureGetLevels", &nvn_tex_get_levels},

        {"nvnTextureViewSetDefaults", &nvn_tv_set_defaults},
        {"nvnTextureViewSetLevels", &nvn_tv_set_levels},
        {"nvnTextureViewSetLayers", &nvn_tv_set_layers},
        {"nvnTextureViewSetFormat", &nvn_tv_set_format},
        {"nvnTextureViewSetTarget", &nvn_tv_set_target},
        {"nvnTextureViewSetSwizzle", &nvn_tv_set_swizzle},
        {"nvnTextureViewSetDepthStencilMode", &nvn_tv_set_ds_mode},
        {"nvnTextureViewGetLevels", &nvn_tv_get_levels},
        {"nvnTextureViewGetTarget", &nvn_tv_get_target},

        {"nvnSamplerBuilderSetDefaults", &nvn_sb_set_defaults},
        {"nvnSamplerBuilderSetMinMagFilter", &nvn_sb_set_filter},
        {"nvnSamplerBuilderSetWrapMode", &nvn_sb_set_wrap},
        {"nvnSamplerBuilderSetLodClamp", &nvn_sb_set_lod_clamp},
        {"nvnSamplerBuilderSetLodBias", &nvn_sb_set_lod_bias},
        {"nvnSamplerBuilderSetMaxAnisotropy", &nvn_sb_set_max_aniso},
        {"nvnSamplerBuilderSetCompare", &nvn_sb_set_compare},
        {"nvnSamplerBuilderSetBorderColor", &nvn_sb_set_border},
        {"nvnSamplerInitialize", &nvn_smp_init},
        {"nvnTexturePoolRegisterTexture", &nvn_tex_pool_register},
        {"nvnSamplerPoolRegisterSampler", &nvn_smp_pool_register},

        {"nvnProgramSetShaders", &nvn_prog_set_shaders},

        {"nvnWindowBuilderSetDefaults", &nvn_wb_set_defaults},
        {"nvnWindowBuilderSetPresentInterval", &nvn_wb_set_interval},
        {"nvnWindowBuilderSetTextures", &nvn_wb_set_textures},
        {"nvnWindowInitialize", &nvn_win_init},
        {"nvnWindowGetPresentInterval", &nvn_win_get_interval},
        {"nvnWindowSetPresentInterval", &nvn_win_set_interval},
        {"nvnWindowAcquireTexture", &nvn_win_acquire_tex},
        {"nvnQueueSubmitCommands", &nvn_queue_submit},
        {"nvnQueuePresentTexture", &nvn_queue_present},
        {"nvnQueueFinish", &nvn_queue_finish},
        {"nvnQueueFenceSync", &nvn_queue_fence_sync},
        {"nvnSyncWait", &nvn_sync_wait},

        {"nvnVertexAttribStateSetDefaults", &nvn_vas_set_defaults},
        {"nvnVertexAttribStateSetFormat", &nvn_vas_set_format},
        {"nvnVertexAttribStateSetStreamIndex", &nvn_vas_set_stream},
        {"nvnVertexStreamStateSetDefaults", &nvn_vss_set_defaults},
        {"nvnVertexStreamStateSetStride", &nvn_vss_set_stride},
        {"nvnVertexStreamStateSetDivisor", &nvn_vss_set_divisor},
        {"nvnBlendStateSetDefaults", &nvn_bs_set_defaults},
        {"nvnBlendStateSetBlendTarget", &nvn_bs_set_target},
        {"nvnBlendStateSetBlendFunc", &nvn_bs_set_func},
        {"nvnBlendStateSetBlendEquation", &nvn_bs_set_eq},
        {"nvnColorStateSetDefaults", &nvn_cs_set_defaults},
        {"nvnColorStateSetBlendEnable", &nvn_cs_set_blend_en},
        {"nvnColorStateSetAlphaTest", &nvn_cs_set_alpha_test},
        {"nvnChannelMaskStateSetDefaults", &nvn_cms_set_defaults},
        {"nvnChannelMaskStateSetChannelMask", &nvn_cms_set_mask},
        {"nvnDepthStencilStateSetDefaults", &nvn_dss_set_defaults},
        {"nvnDepthStencilStateSetDepthTestEnable", &nvn_dss_set_depth_test},
        {"nvnDepthStencilStateSetDepthWriteEnable", &nvn_dss_set_depth_write},
        {"nvnDepthStencilStateSetDepthFunc", &nvn_dss_set_depth_func},
        {"nvnDepthStencilStateSetStencilTestEnable", &nvn_dss_set_stencil_test},
        {"nvnDepthStencilStateSetStencilFunc", &nvn_dss_set_stencil_func},
        {"nvnDepthStencilStateSetStencilOp", &nvn_dss_set_stencil_op},
        {"nvnPolygonStateSetDefaults", &nvn_ps_set_defaults},
        {"nvnPolygonStateSetCullFace", &nvn_ps_set_cull},
        {"nvnPolygonStateSetFrontFace", &nvn_ps_set_front},
        {"nvnPolygonStateSetPolygonMode", &nvn_ps_set_mode},
        {"nvnPolygonStateSetPolygonOffsetEnables", &nvn_ps_set_offset},
        {"nvnMultisampleStateSetDefaults", &nvn_ms_set_defaults},
        {"nvnMultisampleStateSetMultisampleEnable", &nvn_ms_set_enable},
        {"nvnMultisampleStateSetSamples", &nvn_ms_set_samples},
        {"nvnMultisampleStateSetAlphaToCoverageEnable", &nvn_ms_set_a2c},

        {"nvnCommandBufferBeginRecording", &nvn_cb_begin},
        {"nvnCommandBufferEndRecording", &nvn_cb_end},
        {"nvnCommandBufferSetRenderTargets", &nvn_cb_set_rts},
        {"nvnCommandBufferBindProgram", &nvn_cb_bind_prog},
        {"nvnCommandBufferBindUniformBuffer", &nvn_cb_bind_ubo},
        {"nvnCommandBufferBindTexture", &nvn_cb_bind_tex},
        {"nvnCommandBufferBindVertexBuffer", &nvn_cb_bind_vb},
        {"nvnCommandBufferBindVertexAttribState", &nvn_cb_bind_vas},
        {"nvnCommandBufferBindVertexStreamState", &nvn_cb_bind_vss},
        {"nvnCommandBufferBindBlendState", &nvn_cb_bind_bs},
        {"nvnCommandBufferBindColorState", &nvn_cb_bind_cs},
        {"nvnCommandBufferBindChannelMaskState", &nvn_cb_bind_cms},
        {"nvnCommandBufferBindDepthStencilState", &nvn_cb_bind_dss},
        {"nvnCommandBufferBindPolygonState", &nvn_cb_bind_ps},
        {"nvnCommandBufferBindMultisampleState", &nvn_cb_bind_ms},
        {"nvnCommandBufferSetViewport", &nvn_cb_set_viewport},
        {"nvnCommandBufferSetViewports", &nvn_cb_set_viewports},
        {"nvnCommandBufferSetScissor", &nvn_cb_set_scissor},
        {"nvnCommandBufferSetScissors", &nvn_cb_set_scissors},
        {"nvnCommandBufferSetDepthRange", &nvn_cb_set_depth_range},
        {"nvnCommandBufferSetDepthBounds", &nvn_cb_set_depth_bounds},
        {"nvnCommandBufferSetBlendColor", &nvn_cb_set_blend_color},
        {"nvnCommandBufferSetAlphaRef", &nvn_cb_set_alpha_ref},
        {"nvnCommandBufferSetStencilRef", &nvn_cb_set_stencil_ref},
        {"nvnCommandBufferSetStencilMask", &nvn_cb_set_stencil_mask},
        {"nvnCommandBufferSetStencilValueMask", &nvn_cb_set_stencil_vmask},
        {"nvnCommandBufferSetPolygonOffsetClamp", &nvn_cb_set_poly_offset},
        {"nvnCommandBufferSetRasterizerDiscard", &nvn_cb_set_rast_discard},
        {"nvnCommandBufferSetDepthClamp", &nvn_cb_set_depth_clamp},
        {"nvnCommandBufferResetCounter", &nvn_cb_reset_counter},
        {"nvnCommandBufferReportCounter", &nvn_cb_report_counter},
        {"nvnCommandBufferClearTexture", &nvn_cb_clear_tex},
        {"nvnCommandBufferClearColor", &nvn_cb_clear_color},
        {"nvnCommandBufferClearDepthStencil", &nvn_cb_clear_ds},
        {"nvnCommandBufferCopyTextureToTexture", &nvn_cb_copy_t2t},
        {"nvnCommandBufferDownsample", &nvn_cb_downsample},
        {"nvnCommandBufferBarrier", &nvn_cb_barrier},
        {"nvnCommandBufferDrawArrays", &nvn_cb_draw_arrays},
        {"nvnCommandBufferDrawElements", &nvn_cb_draw_elements},
        {"nvnCommandBufferDrawElementsBaseVertex", &nvn_cb_draw_elements_base},
    };
    auto it = kTable.find(name);
    if (it != kTable.end()) return it->second;
    if (name.find("Initialize") != std::string::npos) return &nvn_ret_true;
    return nullptr;
}

}  // namespace b2::gfx
