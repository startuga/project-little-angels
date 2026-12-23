#pragma once

#include <windows.h>

#include <intrin.h>

namespace b2 {

inline constexpr const char* kNeedsFma3 =
    "This processor does not support FMA3, which the game needs (Intel Core since 2013, AMD since 2012).";

// The game code uses FMA3 instructions (see b2_game_code in the generated CMakeLists.txt)
inline bool cpu_has_fma3() {
    int regs[4]{};
    __cpuid(regs, 1);
    return (regs[2] & (1 << 12)) != 0 && IsProcessorFeaturePresent(PF_AVX_INSTRUCTIONS_AVAILABLE);
}

}  // namespace b2
