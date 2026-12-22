#pragma once

#include "runtime/cpu_context.hpp"

#include <cstddef>
#include <string>

namespace b2::hle {

using HleFn = b2::rt::RecompFn;

// Register a named HLE handler (e.g. "memcpy", "_ZN2nn2os9LockMutexEPNS0_9MutexTypeE").
void register_import(const char* symbol_name, HleFn fn);

// Look up registered handler by symbol name (returns nullptr if not registered).
HleFn find_import(const char* symbol_name);

// Allocate a unique synthetic guest VA in the HLE trampoline space (0x06000000+)
// and bind it in b2::rt::dispatch_register_dynamic for indirect calls (BLR / vtable / GOT).
b2::rt::u64 alloc_synthetic_fn_va(const char* symbol_name, HleFn fn);

// Default handler invoked when an unimplemented import is called at runtime.
[[noreturn]] void unimplemented_import_trap(b2::rt::CpuContext& ctx, const char* symbol_name);

// Global HLE trace flag (logs every HLE call when enabled).
extern bool g_trace_hle;
extern bool g_trace_libc;

// Language code that nn::oe reports to the game ("en-US", "ja", ...); see platform/settings.hpp for the known ones.
void set_system_language(const std::string& code);

// Called by each HLE subsystem to register its functions.
void register_all_libc();
void register_all_os();
void register_all_mem_util();
void register_all_fs();
void register_all_platform();
void register_all_graphics();
void register_all_net_stubs();

// Register every subsystem and bind the generated PLT trampoline table.
void init_all_hle();

// Utility helpers for guest strings & logging
std::string read_guest_cstr(b2::rt::u64 guest_addr, std::size_t max_len = 4096);
void hle_log(const char* tag, const char* fmt, ...);
void hle_error(const char* tag, const char* fmt, ...);  // Printed even with --quiet

}  // namespace b2::hle
