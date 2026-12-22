#pragma once

#include "common/types.hpp"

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

struct CompiledShader {
    MaxwellStage stage = MaxwellStage::Unknown;
    std::vector<u32> spirv;
    u32 cbuf_mask = 0;       // bit B set if shader reads c[B] (for B in 2..16)
    u32 tex_used = 0;        // nonzero if shader samples bindless textures
    u32 input_attr_mask = 0; // generic attributes 0..31 read
    u32 output_attr_mask = 0;// generic attributes 0..31 written (VS) or RT mask (FS)
    u32 num_insns = 0;
    u32 num_unsupported = 0;
    std::vector<u64> unsupported_insns;
    std::string info;
};

// Parse NVN 0x98761234 control header + Maxwell 80-byte SPH + SM_50/52 SASS bytecode -> SPIR-V 1.5!
// Optional uint_attr_mask / sint_attr_mask declare matching Vertex Input locations as uvec4 / ivec4
// (required by Vulkan when binding VK_FORMAT_*_UINT / VK_FORMAT_*_SINT vertex attributes).
// Optional fs_rt_mask masks Fragment Shader color attachment outputs (e.g., 0 for depth-only shadow passes).
bool compile_maxwell_to_spirv(
    const u8* ctrl_data,
    std::size_t ctrl_size,
    const u8* gpu_data,
    std::size_t gpu_size,
    CompiledShader& out,
    std::string& err,
    u32 uint_attr_mask = 0,
    u32 sint_attr_mask = 0,
    u32 fs_rt_mask = 0xFFu);

}  // namespace b2::gfx
