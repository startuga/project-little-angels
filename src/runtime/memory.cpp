#include "runtime/memory.hpp"

#ifdef _WIN32
#include <windows.h>
#endif

namespace b2::rt {

u8* g_mem_base = nullptr;
u64 g_mem_size = 0;
u64 g_image_base = 0;

namespace {
bool g_owns_arena = false;
}

bool mem_reserve_arena(u64 reserve_bytes) {
    mem_release_arena();
#ifdef _WIN32
    void* p = VirtualAlloc(nullptr, static_cast<SIZE_T>(reserve_bytes), MEM_RESERVE, PAGE_NOACCESS);
    if (!p) return false;
    g_mem_base = static_cast<u8*>(p);
    g_mem_size = reserve_bytes;
    g_owns_arena = true;
    return true;
#else
    return false;
#endif
}

bool mem_commit_range(u64 guest_addr, u64 size_bytes) {
    if (!g_mem_base || guest_addr + size_bytes > g_mem_size) return false;
    if (!g_owns_arena) return true;
#ifdef _WIN32
    constexpr u64 kPage = 0x1000;
    const u64 lo = guest_addr & ~(kPage - 1);
    const u64 hi = (guest_addr + size_bytes + kPage - 1) & ~(kPage - 1);
    void* p = VirtualAlloc(g_mem_base + lo, static_cast<SIZE_T>(hi - lo), MEM_COMMIT, PAGE_READWRITE);
    return p != nullptr;
#else
    return false;
#endif
}

void mem_release_arena() {
    if (g_owns_arena && g_mem_base) {
#ifdef _WIN32
        VirtualFree(g_mem_base, 0, MEM_RELEASE);
#endif
    }
    g_mem_base = nullptr;
    g_mem_size = 0;
    g_owns_arena = false;
}

void mem_attach_external(u8* base, u64 size_bytes, u64 image_base) {
    mem_release_arena();
    g_mem_base = base;
    g_mem_size = size_bytes;
    g_image_base = image_base;
    g_owns_arena = false;
}

}  // namespace b2::rt
