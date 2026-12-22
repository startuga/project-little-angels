#pragma once

#include "runtime/cpu_context.hpp"

#include <cstddef>

namespace b2::rt {

struct FnTableEntry {
    u64 rel_va;
    RecompFn fn;
};

// Initialize the O(1) indirect dispatch table for `main`'s .text region.
void dispatch_init(u64 image_base, u64 text_size, const FnTableEntry* entries, std::size_t count);

// Register or override a single guest VA (e.g. HLE synthetic function pointers returned by nvnDeviceGetProcAddress).
void dispatch_register_dynamic(u64 guest_va, RecompFn fn);

// O(1) indirect dispatch for BLR / indirect tail-call BR.
void dispatch_indirect(CpuContext& ctx, u64 guest_pc);

// Trap handler for UDF / unreachable code.
[[noreturn]] void trap_udf(u64 pc, u32 imm);

}  // namespace b2::rt
