#pragma once

#include "runtime/cpu_context.hpp"

#include <cstddef>
#include <cstring>

namespace b2::rt {

// Where `main` is in the guest memory. The translated code has it as a constant.
constexpr u64 kMainImageBase = 0x08000000ULL;

// Global base pointer of the reserved guest virtual address arena,
// and guest load base of `main` (kMainImageBase in runtime, 0 in unit tests).
extern u8* g_mem_base;
extern u64 g_mem_size;
extern u64 g_image_base;

bool mem_reserve_arena(u64 reserve_bytes);
bool mem_commit_range(u64 guest_addr, u64 size_bytes);
void mem_release_arena();

// For unit tests using a small caller-owned buffer
void mem_attach_external(u8* base, u64 size_bytes, u64 image_base = 0);

inline u8* guest_ptr(u64 guest_addr) {
    return g_mem_base + guest_addr;
}

// `base` is g_mem_base. The translated functions keep their own copy of it.
template <typename T>
inline T mem_read(const u8* base, u64 guest_addr) {
    T val{};
    std::memcpy(&val, base + guest_addr, sizeof(T));
    return val;
}

template <typename T>
inline T mem_read(u64 guest_addr) {
    return mem_read<T>(g_mem_base, guest_addr);
}

template <typename T>
inline void mem_write(u8* base, u64 guest_addr, T val) {
    std::memcpy(base + guest_addr, &val, sizeof(T));
}

template <typename T>
inline void mem_write(u64 guest_addr, T val) {
    mem_write<T>(g_mem_base, guest_addr, val);
}

}  // namespace b2::rt
