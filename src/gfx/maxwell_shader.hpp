#pragma once

#include "common/types.hpp"

#include <array>
#include <cstddef>
#include <string>
#include <vector>

namespace b2::gfx {

enum class MaxwellStage : u32 {
    Unknown = 0,
    Vertex = 1,
    TessControl = 2,
    TessEval = 3,
    Geometry = 4,
    Fragment = 5,
    Compute = 6,
};

// Bits of the last push constant
inline constexpr u32 kPushDepthMinusOneToOne = 1u;
inline constexpr u32 kPushLowerLeftOrigin = 2u;
inline constexpr u32 kPushShifted = 4u;  // Only for shaders for an `upscaler`: move all by the shift of this picture

// In set 2, for those shaders: the shift, in the units of gl_Position after its division
inline constexpr u32 kShiftBinding = 5u;
// The set with the values of the picture before, with the same bindings as set 0
inline constexpr u32 kValuesBeforeSet = 3u;
// What goes from a Vertex to a Fragment Shader that write `motion`: where the point is and where it was, as x, y and w of gl_Position
inline constexpr u32 kPlaceNow = 28u, kPlaceBefore = 29u;

// Values that every draw gives to its shaders
struct PushValues {
    float point_scale;
    float alpha_ref;
    u32 alpha_func;
    u32 flags;
    // Only for shaders with `more_light`. A picture that can have more light than white cuts nothing of what is drawn to it, so
    // the shader does it: everything above `most` is lost, and the rest times `light`. With 0 the colors stay as they are.
    float light, most;
};

// Size of the bindless descriptor arrays (set 2), shared by the generated SPIR-V and the Vulkan set layout.
// NVN texture handles hold the texture ID in bits 0-19 and the sampler ID in bits 20-31.
inline constexpr u32 kMaxBindlessTextures = 16384;  // Bayonetta 2 creates a pool of 10496
inline constexpr u32 kMaxBindlessSamplers = 4096;   // Every ID a handle can hold (the game uses a pool of 3328)
static_assert((kMaxBindlessTextures & (kMaxBindlessTextures - 1u)) == 0u);
static_assert((kMaxBindlessSamplers & (kMaxBindlessSamplers - 1u)) == 0u);
// Bit of a handle that the game never sets: draw this texture with the sharper filter where it is larger than it is
inline constexpr u32 kSharperTexture = kMaxBindlessTextures;
static_assert(kSharperTexture < 1u << 20);

// In the bank of the handles, after those that a draw can have: the place of the picture of AmbientOcclusion, or 0 without one, and the
// part of a pixel of it that a pixel of the scene is
inline constexpr u32 kShadeWord = 0x120 / 4, kShadePartWord = kShadeWord + 1;

struct CompiledShader {
    MaxwellStage stage = MaxwellStage::Unknown;
    std::vector<u32> spirv;
    u32 cbuf_mask = 0;       // bit B set if shader reads c[B] (for B in 2..16)
    std::array<std::array<u64, 4>, 17> cbuf_reads{};  // bit R of [B][K] set if shader reads value K of row R of c[B], the last bit for all that follow
    u32 tex_used = 0;        // nonzero if shader samples bindless textures
    u32 tex_slots = 0;       // bit S set if it reads the handle of texture S, the first 32 that a draw can have bound
    u32 input_attr_mask = 0; // generic attributes 0..31 read
    u32 output_attr_mask = 0;// generic attributes 0..31 written (VS) or RT mask (FS)
    bool joins_picture = false; // it makes the finished picture out of the 3D scene, texture 0
    u32 num_insns = 0;
    u32 num_unsupported = 0;
    std::vector<u64> unsupported_insns;
};

// Parse NVN 0x98761234 control header + Maxwell 80-byte SPH + SM_50/52 SASS bytecode -> SPIR-V 1.5!
// Optional uint_attr_mask / sint_attr_mask declare matching Vertex Input locations as uvec4 / ivec4
// (required by Vulkan when binding VK_FORMAT_*_UINT / VK_FORMAT_*_SINT vertex attributes).
// Optional fs_rt_mask masks Fragment Shader color attachment outputs (e.g., 0 for depth-only shadow passes).
// Optional extra_outputs adds Vertex outputs that the code does not write, for a Fragment Shader that reads them.
// Optional sharper_textures makes a Fragment Shader look at kSharperTexture in the handles of its textures.
// Optional clean_shadows makes a Fragment Shader that draws the shadows of the sun draw none that a surface makes on itself.
// Optional more_light makes a Fragment Shader look at the last two PushValues.
// Optional scene_light makes the one that `joins_picture` take a scene with more light than white, and leave all of it in the picture.
// Optional ambient_occlusion makes a Fragment Shader of a material look at kShadeWord, and take away light before it adds the fog.
// Optional upscaler makes a Vertex Shader look at kPushShifted.
// Optional motion makes a Vertex Shader also work out where everything was in the picture before, and a Fragment Shader write only from
// where to where, as a part of the picture to the right and down. False if the code already uses what that takes.
bool compile_maxwell_to_spirv(
    const u8* ctrl_data,
    std::size_t ctrl_size,
    const u8* gpu_data,
    std::size_t gpu_size,
    CompiledShader& out,
    std::string& err,
    u32 uint_attr_mask = 0,
    u32 sint_attr_mask = 0,
    u32 fs_rt_mask = 0xFFu,
    u32 extra_outputs = 0,
    bool sharper_textures = false,
    bool clean_shadows = false,
    bool more_light = false,
    bool scene_light = false,
    bool ambient_occlusion = false,
    bool upscaler = false,
    bool motion = false);

}  // namespace b2::gfx
