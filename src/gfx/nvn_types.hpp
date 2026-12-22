#pragma once

#include "common/types.hpp"

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <volk.h>

namespace b2::gfx {

struct NvnFormatInfo {
    VkFormat vk_format = VK_FORMAT_R8G8B8A8_UNORM;
    u32 block_w = 1;
    u32 block_h = 1;
    u32 bytes_per_block = 4;
    bool is_depth = false;
    bool is_stencil = false;
    bool is_srgb = false;
    const char* name = "UNKNOWN";
};

// Complete Switch NVN 53.x NVNformat -> Vulkan format & block metrics mapping.
inline NvnFormatInfo nvn_format_info(u32 nvn_fmt) {
    switch (nvn_fmt) {
        case 0:   return {VK_FORMAT_UNDEFINED, 1, 1, 0, false, false, false, "NONE"};
        case 1:   return {VK_FORMAT_R8_UNORM, 1, 1, 1, false, false, false, "R8"};
        case 2:   return {VK_FORMAT_R8_SNORM, 1, 1, 1, false, false, false, "R8SN"};
        case 3:   return {VK_FORMAT_R8_UINT, 1, 1, 1, false, false, false, "R8UI"};
        case 4:   return {VK_FORMAT_R8_SINT, 1, 1, 1, false, false, false, "R8I"};
        case 5:   return {VK_FORMAT_R16_SFLOAT, 1, 1, 2, false, false, false, "R16F"};
        case 6:   return {VK_FORMAT_R16_UNORM, 1, 1, 2, false, false, false, "R16"};
        case 7:   return {VK_FORMAT_R16_SNORM, 1, 1, 2, false, false, false, "R16SN"};
        case 8:   return {VK_FORMAT_R16_UINT, 1, 1, 2, false, false, false, "R16UI"};
        case 9:   return {VK_FORMAT_R16_SINT, 1, 1, 2, false, false, false, "R16I"};
        case 10:  return {VK_FORMAT_R32_SFLOAT, 1, 1, 4, false, false, false, "R32F"};
        case 11:  return {VK_FORMAT_R32_UINT, 1, 1, 4, false, false, false, "R32UI"};
        case 12:  return {VK_FORMAT_R32_SINT, 1, 1, 4, false, false, false, "R32I"};

        case 13:  return {VK_FORMAT_R8G8_UNORM, 1, 1, 2, false, false, false, "RG8"};
        case 14:  return {VK_FORMAT_R8G8_SNORM, 1, 1, 2, false, false, false, "RG8SN"};
        case 15:  return {VK_FORMAT_R8G8_UINT, 1, 1, 2, false, false, false, "RG8UI"};
        case 16:  return {VK_FORMAT_R8G8_SINT, 1, 1, 2, false, false, false, "RG8I"};
        case 17:  return {VK_FORMAT_R16G16_SFLOAT, 1, 1, 4, false, false, false, "RG16F"};
        case 18:  return {VK_FORMAT_R16G16_UNORM, 1, 1, 4, false, false, false, "RG16"};
        case 19:  return {VK_FORMAT_R16G16_SNORM, 1, 1, 4, false, false, false, "RG16SN"};
        case 20:  return {VK_FORMAT_R16G16_UINT, 1, 1, 4, false, false, false, "RG16UI"};
        case 21:  return {VK_FORMAT_R16G16_SINT, 1, 1, 4, false, false, false, "RG16I"};
        case 22:  return {VK_FORMAT_R32G32_SFLOAT, 1, 1, 8, false, false, false, "RG32F"};
        case 23:  return {VK_FORMAT_R32G32_UINT, 1, 1, 8, false, false, false, "RG32UI"};
        case 24:  return {VK_FORMAT_R32G32_SINT, 1, 1, 8, false, false, false, "RG32I"};

        case 25:  return {VK_FORMAT_R8G8B8_UNORM, 1, 1, 3, false, false, false, "RGB8"};
        case 26:  return {VK_FORMAT_R8G8B8_SNORM, 1, 1, 3, false, false, false, "RGB8SN"};
        case 27:  return {VK_FORMAT_R8G8B8_UINT, 1, 1, 3, false, false, false, "RGB8UI"};
        case 28:  return {VK_FORMAT_R8G8B8_SINT, 1, 1, 3, false, false, false, "RGB8I"};
        case 29:  return {VK_FORMAT_R16G16B16_SFLOAT, 1, 1, 6, false, false, false, "RGB16F"};
        case 30:  return {VK_FORMAT_R16G16B16_UNORM, 1, 1, 6, false, false, false, "RGB16"};
        case 31:  return {VK_FORMAT_R16G16B16_SNORM, 1, 1, 6, false, false, false, "RGB16SN"};
        case 32:  return {VK_FORMAT_R16G16B16_UINT, 1, 1, 6, false, false, false, "RGB16UI"};
        case 33:  return {VK_FORMAT_R16G16B16_SINT, 1, 1, 6, false, false, false, "RGB16I"};
        case 34:  return {VK_FORMAT_R32G32B32_SFLOAT, 1, 1, 12, false, false, false, "RGB32F"};
        case 35:  return {VK_FORMAT_R32G32B32_UINT, 1, 1, 12, false, false, false, "RGB32UI"};
        case 36:  return {VK_FORMAT_R32G32B32_SINT, 1, 1, 12, false, false, false, "RGB32I"};

        case 37:  return {VK_FORMAT_R8G8B8A8_UNORM, 1, 1, 4, false, false, false, "RGBA8"};
        case 38:  return {VK_FORMAT_R8G8B8A8_SNORM, 1, 1, 4, false, false, false, "RGBA8SN"};
        case 39:  return {VK_FORMAT_R8G8B8A8_UINT, 1, 1, 4, false, false, false, "RGBA8UI"};
        case 40:  return {VK_FORMAT_R8G8B8A8_SINT, 1, 1, 4, false, false, false, "RGBA8I"};
        case 41:  return {VK_FORMAT_R16G16B16A16_SFLOAT, 1, 1, 8, false, false, false, "RGBA16F"};
        case 42:  return {VK_FORMAT_R16G16B16A16_UNORM, 1, 1, 8, false, false, false, "RGBA16"};
        case 43:  return {VK_FORMAT_R16G16B16A16_SNORM, 1, 1, 8, false, false, false, "RGBA16SN"};
        case 44:  return {VK_FORMAT_R16G16B16A16_UINT, 1, 1, 8, false, false, false, "RGBA16UI"};
        case 45:  return {VK_FORMAT_R16G16B16A16_SINT, 1, 1, 8, false, false, false, "RGBA16I"};
        case 46:  return {VK_FORMAT_R32G32B32A32_SFLOAT, 1, 1, 16, false, false, false, "RGBA32F"};
        case 47:  return {VK_FORMAT_R32G32B32A32_UINT, 1, 1, 16, false, false, false, "RGBA32UI"};
        case 48:  return {VK_FORMAT_R32G32B32A32_SINT, 1, 1, 16, false, false, false, "RGBA32I"};

        case 49:  return {VK_FORMAT_S8_UINT, 1, 1, 1, false, true, false, "STENCIL8"};
        case 50:  return {VK_FORMAT_D16_UNORM, 1, 1, 2, true, false, false, "DEPTH16"};
        case 51:  return {VK_FORMAT_X8_D24_UNORM_PACK32, 1, 1, 4, true, false, false, "DEPTH24"};
        case 52:  return {VK_FORMAT_D32_SFLOAT, 1, 1, 4, true, false, false, "DEPTH32F"};
        case 53:  return {VK_FORMAT_D24_UNORM_S8_UINT, 1, 1, 4, true, true, false, "DEPTH24_STENCIL8"};
        case 54:  return {VK_FORMAT_D32_SFLOAT_S8_UINT, 1, 1, 8, true, true, false, "DEPTH32F_STENCIL8"};

        case 55:  return {VK_FORMAT_R8G8B8A8_SRGB, 1, 1, 4, false, false, true, "RGBX8_SRGB"};
        case 56:  return {VK_FORMAT_R8G8B8A8_SRGB, 1, 1, 4, false, false, true, "RGBA8_SRGB"};
        case 57:  return {VK_FORMAT_R4G4B4A4_UNORM_PACK16, 1, 1, 2, false, false, false, "RGBA4"};
        case 58:  return {VK_FORMAT_R5G6B5_UNORM_PACK16, 1, 1, 2, false, false, false, "RGB5"};
        case 59:  return {VK_FORMAT_A1R5G5B5_UNORM_PACK16, 1, 1, 2, false, false, false, "RGB5A1"};
        case 60:  return {VK_FORMAT_R5G6B5_UNORM_PACK16, 1, 1, 2, false, false, false, "RGB565"};
        case 61:  return {VK_FORMAT_A2B10G10R10_UNORM_PACK32, 1, 1, 4, false, false, false, "RGB10A2"};
        case 62:  return {VK_FORMAT_A2B10G10R10_UINT_PACK32, 1, 1, 4, false, false, false, "RGB10A2UI"};
        case 63:  return {VK_FORMAT_B10G11R11_UFLOAT_PACK32, 1, 1, 4, false, false, false, "R11G11B10F"};
        case 64:  return {VK_FORMAT_E5B9G9R9_UFLOAT_PACK32, 1, 1, 4, false, false, false, "RGB9E5F"};

        case 65:  return {VK_FORMAT_BC1_RGB_UNORM_BLOCK, 4, 4, 8, false, false, false, "RGB_DXT1"};
        case 66:  return {VK_FORMAT_BC1_RGBA_UNORM_BLOCK, 4, 4, 8, false, false, false, "RGBA_DXT1"};
        case 67:  return {VK_FORMAT_BC2_UNORM_BLOCK, 4, 4, 16, false, false, false, "RGBA_DXT3"};
        case 68:  return {VK_FORMAT_BC3_UNORM_BLOCK, 4, 4, 16, false, false, false, "RGBA_DXT5"};
        case 69:  return {VK_FORMAT_BC1_RGB_SRGB_BLOCK, 4, 4, 8, false, false, true, "RGB_DXT1_SRGB"};
        case 70:  return {VK_FORMAT_BC1_RGBA_SRGB_BLOCK, 4, 4, 8, false, false, true, "RGBA_DXT1_SRGB"};
        case 71:  return {VK_FORMAT_BC2_SRGB_BLOCK, 4, 4, 16, false, false, true, "RGBA_DXT3_SRGB"};
        case 72:  return {VK_FORMAT_BC3_SRGB_BLOCK, 4, 4, 16, false, false, true, "RGBA_DXT5_SRGB"};
        case 73:  return {VK_FORMAT_BC4_UNORM_BLOCK, 4, 4, 8, false, false, false, "RGTC1_UNORM"};
        case 74:  return {VK_FORMAT_BC4_SNORM_BLOCK, 4, 4, 8, false, false, false, "RGTC1_SNORM"};
        case 75:  return {VK_FORMAT_BC5_UNORM_BLOCK, 4, 4, 16, false, false, false, "RGTC2_UNORM"};
        case 76:  return {VK_FORMAT_BC5_SNORM_BLOCK, 4, 4, 16, false, false, false, "RGTC2_SNORM"};
        case 77:  return {VK_FORMAT_BC7_UNORM_BLOCK, 4, 4, 16, false, false, false, "BPTC_UNORM"};
        case 78:  return {VK_FORMAT_BC7_SRGB_BLOCK, 4, 4, 16, false, false, true, "BPTC_UNORM_SRGB"};
        case 79:  return {VK_FORMAT_BC6H_SFLOAT_BLOCK, 4, 4, 16, false, false, false, "BPTC_SFLOAT"};
        case 80:  return {VK_FORMAT_BC6H_UFLOAT_BLOCK, 4, 4, 16, false, false, false, "BPTC_UFLOAT"};

        case 81:  return {VK_FORMAT_R8_USCALED, 1, 1, 1, false, false, false, "R8_UI2F"};
        case 82:  return {VK_FORMAT_R8_SSCALED, 1, 1, 1, false, false, false, "R8_I2F"};
        case 83:  return {VK_FORMAT_R16_USCALED, 1, 1, 2, false, false, false, "R16_UI2F"};
        case 84:  return {VK_FORMAT_R16_SSCALED, 1, 1, 2, false, false, false, "R16_I2F"};
        case 85:  return {VK_FORMAT_R32_UINT, 1, 1, 4, false, false, false, "R32_UI2F"};
        case 86:  return {VK_FORMAT_R32_SINT, 1, 1, 4, false, false, false, "R32_I2F"};
        case 87:  return {VK_FORMAT_R8G8_USCALED, 1, 1, 2, false, false, false, "RG8_UI2F"};
        case 88:  return {VK_FORMAT_R8G8_SSCALED, 1, 1, 2, false, false, false, "RG8_I2F"};
        case 89:  return {VK_FORMAT_R16G16_USCALED, 1, 1, 4, false, false, false, "RG16_UI2F"};
        case 90:  return {VK_FORMAT_R16G16_SSCALED, 1, 1, 4, false, false, false, "RG16_I2F"};
        case 91:  return {VK_FORMAT_R32G32_UINT, 1, 1, 8, false, false, false, "RG32_UI2F"};
        case 92:  return {VK_FORMAT_R32G32_SINT, 1, 1, 8, false, false, false, "RG32_I2F"};
        case 99:  return {VK_FORMAT_R8G8B8A8_USCALED, 1, 1, 4, false, false, false, "RGBA8_UI2F"};
        case 100: return {VK_FORMAT_R8G8B8A8_SSCALED, 1, 1, 4, false, false, false, "RGBA8_I2F"};
        case 101: return {VK_FORMAT_R16G16B16A16_USCALED, 1, 1, 8, false, false, false, "RGBA16_UI2F"};
        case 102: return {VK_FORMAT_R16G16B16A16_SSCALED, 1, 1, 8, false, false, false, "RGBA16_I2F"};
        case 105: return {VK_FORMAT_A2B10G10R10_SNORM_PACK32, 1, 1, 4, false, false, false, "RGB10A2SN"};
        case 106: return {VK_FORMAT_A2B10G10R10_SINT_PACK32, 1, 1, 4, false, false, false, "RGB10A2I"};
        case 107: return {VK_FORMAT_A2B10G10R10_USCALED_PACK32, 1, 1, 4, false, false, false, "RGB10A2_UI2F"};
        case 108: return {VK_FORMAT_A2B10G10R10_SSCALED_PACK32, 1, 1, 4, false, false, false, "RGB10A2_I2F"};

        case 109: return {VK_FORMAT_R8G8B8A8_UNORM, 1, 1, 4, false, false, false, "RGBX8"};
        case 110: return {VK_FORMAT_R8G8B8A8_SNORM, 1, 1, 4, false, false, false, "RGBX8SN"};
        case 111: return {VK_FORMAT_R8G8B8A8_UINT, 1, 1, 4, false, false, false, "RGBX8UI"};
        case 112: return {VK_FORMAT_R8G8B8A8_SINT, 1, 1, 4, false, false, false, "RGBX8I"};
        case 113: return {VK_FORMAT_R16G16B16A16_SFLOAT, 1, 1, 8, false, false, false, "RGBX16F"};
        case 114: return {VK_FORMAT_R16G16B16A16_UNORM, 1, 1, 8, false, false, false, "RGBX16"};
        case 115: return {VK_FORMAT_R16G16B16A16_SNORM, 1, 1, 8, false, false, false, "RGBX16SN"};
        case 116: return {VK_FORMAT_R16G16B16A16_UINT, 1, 1, 8, false, false, false, "RGBX16UI"};
        case 117: return {VK_FORMAT_R16G16B16A16_SINT, 1, 1, 8, false, false, false, "RGBX16I"};
        case 118: return {VK_FORMAT_R32G32B32A32_SFLOAT, 1, 1, 16, false, false, false, "RGBX32F"};
        case 119: return {VK_FORMAT_R32G32B32A32_UINT, 1, 1, 16, false, false, false, "RGBX32UI"};
        case 120: return {VK_FORMAT_R32G32B32A32_SINT, 1, 1, 16, false, false, false, "RGBX32I"};

        // ASTC LDR formats (121..148)
        case 121: return {VK_FORMAT_ASTC_4x4_UNORM_BLOCK, 4, 4, 16, false, false, false, "ASTC_4x4"};
        case 122: return {VK_FORMAT_ASTC_5x4_UNORM_BLOCK, 5, 4, 16, false, false, false, "ASTC_5x4"};
        case 123: return {VK_FORMAT_ASTC_5x5_UNORM_BLOCK, 5, 5, 16, false, false, false, "ASTC_5x5"};
        case 124: return {VK_FORMAT_ASTC_6x5_UNORM_BLOCK, 6, 5, 16, false, false, false, "ASTC_6x5"};
        case 125: return {VK_FORMAT_ASTC_6x6_UNORM_BLOCK, 6, 6, 16, false, false, false, "ASTC_6x6"};
        case 126: return {VK_FORMAT_ASTC_8x5_UNORM_BLOCK, 8, 5, 16, false, false, false, "ASTC_8x5"};
        case 127: return {VK_FORMAT_ASTC_8x6_UNORM_BLOCK, 8, 6, 16, false, false, false, "ASTC_8x6"};
        case 128: return {VK_FORMAT_ASTC_8x8_UNORM_BLOCK, 8, 8, 16, false, false, false, "ASTC_8x8"};
        case 129: return {VK_FORMAT_ASTC_10x5_UNORM_BLOCK, 10, 5, 16, false, false, false, "ASTC_10x5"};
        case 130: return {VK_FORMAT_ASTC_10x6_UNORM_BLOCK, 10, 6, 16, false, false, false, "ASTC_10x6"};
        case 131: return {VK_FORMAT_ASTC_10x8_UNORM_BLOCK, 10, 8, 16, false, false, false, "ASTC_10x8"};
        case 132: return {VK_FORMAT_ASTC_10x10_UNORM_BLOCK, 10, 10, 16, false, false, false, "ASTC_10x10"};
        case 133: return {VK_FORMAT_ASTC_12x10_UNORM_BLOCK, 12, 10, 16, false, false, false, "ASTC_12x10"};
        case 134: return {VK_FORMAT_ASTC_12x12_UNORM_BLOCK, 12, 12, 16, false, false, false, "ASTC_12x12"};

        case 135: return {VK_FORMAT_ASTC_4x4_SRGB_BLOCK, 4, 4, 16, false, false, true, "ASTC_4x4_SRGB"};
        case 136: return {VK_FORMAT_ASTC_5x4_SRGB_BLOCK, 5, 4, 16, false, false, true, "ASTC_5x4_SRGB"};
        case 137: return {VK_FORMAT_ASTC_5x5_SRGB_BLOCK, 5, 5, 16, false, false, true, "ASTC_5x5_SRGB"};
        case 138: return {VK_FORMAT_ASTC_6x5_SRGB_BLOCK, 6, 5, 16, false, false, true, "ASTC_6x5_SRGB"};
        case 139: return {VK_FORMAT_ASTC_6x6_SRGB_BLOCK, 6, 6, 16, false, false, true, "ASTC_6x6_SRGB"};
        case 140: return {VK_FORMAT_ASTC_8x5_SRGB_BLOCK, 8, 5, 16, false, false, true, "ASTC_8x5_SRGB"};
        case 141: return {VK_FORMAT_ASTC_8x6_SRGB_BLOCK, 8, 6, 16, false, false, true, "ASTC_8x6_SRGB"};
        case 142: return {VK_FORMAT_ASTC_8x8_SRGB_BLOCK, 8, 8, 16, false, false, true, "ASTC_8x8_SRGB"};
        case 143: return {VK_FORMAT_ASTC_10x5_SRGB_BLOCK, 10, 5, 16, false, false, true, "ASTC_10x5_SRGB"};
        case 144: return {VK_FORMAT_ASTC_10x6_SRGB_BLOCK, 10, 6, 16, false, false, true, "ASTC_10x6_SRGB"};
        case 145: return {VK_FORMAT_ASTC_10x8_SRGB_BLOCK, 10, 8, 16, false, false, true, "ASTC_10x8_SRGB"};
        case 146: return {VK_FORMAT_ASTC_10x10_SRGB_BLOCK, 10, 10, 16, false, false, true, "ASTC_10x10_SRGB"};
        case 147: return {VK_FORMAT_ASTC_12x10_SRGB_BLOCK, 12, 10, 16, false, false, true, "ASTC_12x10_SRGB"};
        case 148: return {VK_FORMAT_ASTC_12x12_SRGB_BLOCK, 12, 12, 16, false, false, true, "ASTC_12x12_SRGB"};

        case 149: return {VK_FORMAT_B5G6R5_UNORM_PACK16, 1, 1, 2, false, false, false, "BGR565"};
        case 150: return {VK_FORMAT_B5G5R5A1_UNORM_PACK16, 1, 1, 2, false, false, false, "BGR5"};
        case 151: return {VK_FORMAT_B5G5R5A1_UNORM_PACK16, 1, 1, 2, false, false, false, "BGR5A1"};
        case 152: return {VK_FORMAT_A1R5G5B5_UNORM_PACK16, 1, 1, 2, false, false, false, "A1BGR5"};
        case 153: return {VK_FORMAT_B8G8R8A8_UNORM, 1, 1, 4, false, false, false, "BGRX8"};
        case 154: return {VK_FORMAT_B8G8R8A8_UNORM, 1, 1, 4, false, false, false, "BGRA8"};
        case 155: return {VK_FORMAT_B8G8R8A8_SRGB, 1, 1, 4, false, false, true, "BGRX8_SRGB"};
        case 156: return {VK_FORMAT_B8G8R8A8_SRGB, 1, 1, 4, false, false, true, "BGRA8_SRGB"};

        default:  return {VK_FORMAT_R8G8B8A8_UNORM, 1, 1, 4, false, false, false, "UNKNOWN_FALLBACK"};
    }
}

inline VkCompareOp nvn_compare_to_vk(u32 f) {
    switch (f) {
        case 1: return VK_COMPARE_OP_NEVER;
        case 2: return VK_COMPARE_OP_LESS;
        case 3: return VK_COMPARE_OP_EQUAL;
        case 4: return VK_COMPARE_OP_LESS_OR_EQUAL;
        case 5: return VK_COMPARE_OP_GREATER;
        case 6: return VK_COMPARE_OP_NOT_EQUAL;
        case 7: return VK_COMPARE_OP_GREATER_OR_EQUAL;
        case 8: return VK_COMPARE_OP_ALWAYS;
        default: return VK_COMPARE_OP_ALWAYS;
    }
}

inline VkBlendFactor nvn_blend_factor_to_vk(u32 f) {
    switch (f) {
        case 1:   return VK_BLEND_FACTOR_ZERO;
        case 2:   return VK_BLEND_FACTOR_ONE;
        case 3:   return VK_BLEND_FACTOR_SRC_COLOR;
        case 4:   return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
        case 5:   return VK_BLEND_FACTOR_SRC_ALPHA;
        case 6:   return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        case 7:   return VK_BLEND_FACTOR_DST_ALPHA;
        case 8:   return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
        case 9:   return VK_BLEND_FACTOR_DST_COLOR;
        case 10:  return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
        case 11:  return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
        case 17:  return VK_BLEND_FACTOR_SRC1_COLOR;
        case 18:  return VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR;
        case 19:  return VK_BLEND_FACTOR_SRC1_ALPHA;
        case 20:  return VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA;
        case 97:  return VK_BLEND_FACTOR_CONSTANT_COLOR;
        case 98:  return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
        case 99:  return VK_BLEND_FACTOR_CONSTANT_ALPHA;
        case 100: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
        default:  return VK_BLEND_FACTOR_ONE;
    }
}

inline VkBlendOp nvn_blend_op_to_vk(u32 op) {
    switch (op) {
        case 1: return VK_BLEND_OP_ADD;
        case 2: return VK_BLEND_OP_SUBTRACT;
        case 3: return VK_BLEND_OP_REVERSE_SUBTRACT;
        case 4: return VK_BLEND_OP_MIN;
        case 5: return VK_BLEND_OP_MAX;
        default: return VK_BLEND_OP_ADD;
    }
}

inline VkStencilOp nvn_stencil_op_to_vk(u32 op) {
    switch (op) {
        case 1: return VK_STENCIL_OP_KEEP;
        case 2: return VK_STENCIL_OP_ZERO;
        case 3: return VK_STENCIL_OP_REPLACE;
        case 4: return VK_STENCIL_OP_INCREMENT_AND_CLAMP;
        case 5: return VK_STENCIL_OP_DECREMENT_AND_CLAMP;
        case 6: return VK_STENCIL_OP_INVERT;
        case 7: return VK_STENCIL_OP_INCREMENT_AND_WRAP;
        case 8: return VK_STENCIL_OP_DECREMENT_AND_WRAP;
        default: return VK_STENCIL_OP_KEEP;
    }
}

inline VkPrimitiveTopology nvn_prim_to_vk(u32 p) {
    switch (p) {
        case 0:  return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
        case 1:  return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
        case 2:  return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;  // LINE_LOOP approx
        case 3:  return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
        case 4:  return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        case 5:  return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
        case 6:  return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
        case 10: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY;
        case 11: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY;
        case 12: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY;
        case 13: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY;
        case 14: return VK_PRIMITIVE_TOPOLOGY_PATCH_LIST;
        default: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    }
}

inline VkComponentSwizzle nvn_swizzle_to_vk(u32 s) {
    switch (s) {
        case 0: return VK_COMPONENT_SWIZZLE_ZERO;
        case 1: return VK_COMPONENT_SWIZZLE_ONE;
        case 2: return VK_COMPONENT_SWIZZLE_R;
        case 3: return VK_COMPONENT_SWIZZLE_G;
        case 4: return VK_COMPONENT_SWIZZLE_B;
        case 5: return VK_COMPONENT_SWIZZLE_A;
        default: return VK_COMPONENT_SWIZZLE_IDENTITY;
    }
}

inline VkSamplerAddressMode nvn_wrap_to_vk(u32 w) {
    switch (w) {
        case 0: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        case 1: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
        case 2: return VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE;
        case 3: return VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE;
        case 4: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
        case 5: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
        case 6: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
        case 7: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        default: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    }
}

inline VkImageViewType nvn_target_to_vk_view(u32 target) {
    switch (target) {
        case 0: return VK_IMAGE_VIEW_TYPE_1D;
        case 1: return VK_IMAGE_VIEW_TYPE_2D;
        case 2: return VK_IMAGE_VIEW_TYPE_3D;
        case 3: return VK_IMAGE_VIEW_TYPE_1D_ARRAY;
        case 4: return VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        case 5: return VK_IMAGE_VIEW_TYPE_2D;        // 2D_MULTISAMPLE
        case 6: return VK_IMAGE_VIEW_TYPE_2D_ARRAY;  // 2D_MULTISAMPLE_ARRAY
        case 7: return VK_IMAGE_VIEW_TYPE_2D;        // RECTANGLE
        case 8: return VK_IMAGE_VIEW_TYPE_CUBE;
        case 9: return VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
        default: return VK_IMAGE_VIEW_TYPE_2D;
    }
}

}  // namespace b2::gfx
