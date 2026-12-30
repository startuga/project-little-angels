#pragma once

#include "platform/settings.hpp"

#include <algorithm>
#include <iterator>
#include <string_view>

namespace b2::platform {

// What each upscaler needs. The files belong to NVIDIA, AMD and Intel and do not come with the game: the launcher downloads the one
// that the player chooses, always this version of it, from where its owner gives it out.
struct UpscalerFile {
    Upscaler which;
    std::string_view label;  // As it is shown
    std::string_view owner;
    const char* name;           // In the folder kUpscalerFolder
    std::string_view source;    // For the player to see
    std::string_view url;
    std::string_view license;  // The page with its text
    u64 size;
    std::string_view sha256;
    bool needs_visual_cpp;  // The Microsoft Visual C++ Redistributable (x64), which not every PC has
};

inline constexpr UpscalerFile kUpscalerFiles[] = {
    {Upscaler::Dlss, "NVIDIA DLSS", "NVIDIA", "nvngx_dlss.dll", "github.com/NVIDIA/DLSS",
     "https://raw.githubusercontent.com/NVIDIA/DLSS/9981c6350dc58c0ce21f024fd65e31e851c31689/lib/Windows_x86_64/rel/nvngx_dlss.dll",
     "https://github.com/NVIDIA/DLSS/blob/9981c6350dc58c0ce21f024fd65e31e851c31689/LICENSE.txt",
     58'956'912, "d00b5b0ab29c3ca101b70c3a5ecb3a01b7ef33766a3383a28a18623083e6123e", false},
    {Upscaler::Fsr, "AMD FSR", "AMD", "amd_fidelityfx_upscaler_vk.dll", "github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK",
     "https://raw.githubusercontent.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/7539ae8b6568ad29ed78a753404351daf3b5cca7/Kits/FidelityFX/signedbin/"
     "amd_fidelityfx_upscaler_vk.dll",
     "https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/7539ae8b6568ad29ed78a753404351daf3b5cca7/docs/license.md",
     36'135'696, "4a7e895af6e0b615d40a84d59eb8c2b1054ad91cdd0c739567940270d51bdab7", true},
    {Upscaler::Xess, "Intel XeSS", "Intel", "libxess.dll", "github.com/intel/xess",
     "https://raw.githubusercontent.com/intel/xess/8fe81bdbbaf00b3c1b733fd0d830c333dc84e6f0/bin/libxess.dll",
     "https://github.com/intel/xess/blob/8fe81bdbbaf00b3c1b733fd0d830c333dc84e6f0/LICENSE.txt",
     77'795'704, "251659dd84a3e84de67c886a4186e01f3eca49b00641906fe38bb6b807e5d5b7", true},
};

// Null for Upscaler::Off
constexpr const UpscalerFile* file_of(Upscaler which) {
    const auto* const it = std::ranges::find(kUpscalerFiles, which, &UpscalerFile::which);
    return it == std::end(kUpscalerFiles) ? nullptr : it;
}

}  // namespace b2::platform
