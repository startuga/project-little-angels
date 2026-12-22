#pragma once

#include "aarch64/insn.hpp"

namespace b2::a64 {

DecodedInsn decode_insn(u32 raw, u64 pc = 0);

}  // namespace b2::a64
