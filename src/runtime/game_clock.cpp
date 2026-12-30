#include "runtime/game_clock.hpp"

#include <atomic>
#include <mutex>

#ifdef _WIN32
#include <windows.h>
#endif

namespace b2::rt {
namespace {

std::mutex g_mtx;
u64 g_held_at = 0, g_held_for = 0;  // Ticks: when it stopped, and how long all the earlier times lasted
std::atomic<bool> g_held{false};

u64 real_ticks() {
#ifdef _WIN32
    static const LARGE_INTEGER frequency = [] { LARGE_INTEGER f{}; QueryPerformanceFrequency(&f); return f; }();
    static const LARGE_INTEGER start = [] { LARGE_INTEGER t{}; QueryPerformanceCounter(&t); return t; }();
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    const u64 passed = static_cast<u64>(now.QuadPart - start.QuadPart), per_second = static_cast<u64>(frequency.QuadPart);
    return (passed / per_second) * kTicksPerSecond + ((passed % per_second) * kTicksPerSecond) / per_second;
#else
    return 0;
#endif
}

}  // namespace

u64 game_ticks() {
    std::lock_guard lk(g_mtx);
    return (g_held ? g_held_at : real_ticks()) - g_held_for;
}

void hold_game_time(bool held) {
    std::lock_guard lk(g_mtx);
    if (g_held == held) return;
    if (held) g_held_at = real_ticks();
    else g_held_for += real_ticks() - g_held_at;
    g_held = held;
}

bool game_time_held() { return g_held; }

}  // namespace b2::rt
