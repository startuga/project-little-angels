#include "hle/hle_registry.hpp"
#include "platform/host_audio.hpp"
#include "runtime/game_clock.hpp"
#include "runtime/memory.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <chrono>
#include <iostream>
#include <thread>
#include <vector>

using b2::u16;
using b2::rt::CpuContext;
using b2::rt::u32;
using b2::rt::u64;
using b2::rt::u8;

namespace {

int g_failures = 0;

void expect(bool ok, const char* what) {
    if (ok) return;
    std::cerr << "[FAIL] " << what << "\n";
    ++g_failures;
}

constexpr u64 kState = 0x1000, kHandle = 0x2000;
constexpr u8 kGarbage = 0x45;  // positive as an i32 (like the leftovers seen in the game's stack) and with bit 0 set
std::vector<u8> g_mem(0x20000);

u32 call_on_garbage(const char* symbol, u64 arg1) {
    std::fill(g_mem.begin(), g_mem.end(), kGarbage);
    CpuContext ctx{};
    ctx.x[0] = kState;
    ctx.x[1] = arg1;
    b2::hle::find_import(symbol)(ctx);
    return static_cast<u32>(ctx.x[0]);
}

// The game reads these states without checking the return value: garbage left in them becomes phantom input.
void test_no_phantom_touch() {
    const u32 states = call_on_garbage("_ZN2nn3hid20GetTouchScreenStatesILm1EEEiPNS0_16TouchScreenStateIXT_EEEi", 1);
    expect(states == 1, "one touch state is returned");
    expect(b2::rt::mem_read<u32>(kState + 0x08) == 0, "no finger on the touch screen");
    expect(b2::rt::mem_read<u32>(kState + 0x20) == 0 && b2::rt::mem_read<u32>(kState + 0x24) == 0, "no touch position");
    expect(g_mem[kState + 0x38] == kGarbage, "nothing is written past the touch state");
}

void test_motion_sensor_disconnected() {
    call_on_garbage("_ZN2nn3hid21GetSixAxisSensorStateEPNS0_18SixAxisSensorStateERKNS0_19SixAxisSensorHandleE", kHandle);
    expect((b2::rt::mem_read<u32>(kState + 0x58) & 1u) == 0, "the motion sensor is not connected");
    expect(g_mem[kState + 0x60] == kGarbage, "nothing is written past the sensor state");
}

u64 audio(const char* symbol, u64 arg1 = 0, u64 arg2 = 0) {
    CpuContext ctx{};
    ctx.x[0] = 0x3000;
    ctx.x[1] = arg1;
    ctx.x[2] = arg2;
    b2::hle::find_import(symbol)(ctx);
    return ctx.x[0];
}

constexpr const char* kOpen = "_ZN2nn5audio19OpenDefaultAudioOutEPNS0_8AudioOutEPNS_2os11SystemEventERKNS0_17AudioOutParameterE";
constexpr const char* kStart = "_ZN2nn5audio13StartAudioOutEPNS0_8AudioOutE";
constexpr const char* kAppend = "_ZN2nn5audio20AppendAudioOutBufferEPNS0_8AudioOutEPNS0_14AudioOutBufferE";
constexpr const char* kReleased = "_ZN2nn5audio25GetReleasedAudioOutBufferEPNS0_8AudioOutE";
constexpr const char* kClose = "_ZN2nn5audio13CloseAudioOutEPNS0_8AudioOutE";

// Once CloseAudioOut returns, the game may free its buffers: a sound opened later must not hand them back.
void test_closed_audio_forgets_its_buffers(bool muted) {
    b2::platform::audio_config().muted = muted;
    std::fill(g_mem.begin(), g_mem.end(), u8{0});
    for (int round = 0; round < 5; ++round) {
        audio(kOpen);
        expect(audio(kReleased) == 0, "a new sound output starts with no buffers");
        for (u64 buf = 0x3100; buf < 0x3300; buf += 0x40) {
            b2::rt::mem_write<u64>(buf + 0x08, 0x10000);
            b2::rt::mem_write<u64>(buf + 0x18, 1024);
            audio(kAppend, buf);
        }
        audio(kStart);
        u64 first = 0;
        for (int i = 0; i < 1000 && first == 0; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            first = audio(kReleased);
        }
        expect(first == 0x3100, "the first buffer comes back after playing");
        std::this_thread::sleep_for(std::chrono::milliseconds(3 * round));
        audio(kClose);
        expect(audio(kReleased) == 0, "a closed sound output has no buffers");
    }
    b2::platform::audio_config().muted = true;
}

// The game's sound and videos follow the pace of the buffers, which must stay right when nothing plays them.
void test_silent_audio_keeps_time(bool muted, const char* what) {
    using Clock = std::chrono::steady_clock;
    b2::platform::audio_config().muted = muted;
    std::fill(g_mem.begin(), g_mem.end(), u8{0});
    audio(kOpen);
    for (u64 buf = 0x3100; buf < 0x3200; buf += 0x40) {
        b2::rt::mem_write<u64>(buf + 0x08, 0x10000);
        b2::rt::mem_write<u64>(buf + 0x18, 19200);  // 100 ms at 48 kHz stereo
        audio(kAppend, buf);
    }
    audio(kStart);
    const auto start = Clock::now();
    int released = 0;
    while (released < 4 && Clock::now() - start < std::chrono::seconds(5)) {
        if (audio(kReleased) != 0) ++released;
        else std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const auto took = Clock::now() - start;
    audio(kClose);
    expect(released == 4, "every buffer comes back");
    expect(took >= std::chrono::milliseconds(290) && took < std::chrono::seconds(2), what);  // The first is taken at once
    b2::platform::audio_config().muted = true;
}

// While the game is held nothing may go on: with a sound that does, its videos would be ahead of their picture afterwards.
void test_held_game(bool muted) {
    using namespace std::chrono_literals;
    b2::platform::audio_config().muted = muted;
    std::fill(g_mem.begin(), g_mem.end(), u8{0});
    audio(kOpen);
    for (u64 buf = 0x3100; buf < 0x3500; buf += 0x40) {
        b2::rt::mem_write<u64>(buf + 0x08, 0x10000);
        b2::rt::mem_write<u64>(buf + 0x18, 3840);  // 20 ms
        audio(kAppend, buf);
    }
    audio(kStart);
    const auto released = [](std::chrono::milliseconds time) {
        int n = 0;
        for (const auto end = std::chrono::steady_clock::now() + time; std::chrono::steady_clock::now() < end; std::this_thread::sleep_for(1ms)) n += audio(kReleased) != 0;
        return n;
    };
    released(50ms);
    const u64 before = b2::rt::game_ticks();
    b2::rt::hold_game_time(true);
    const u64 at = b2::rt::game_ticks();
    released(30ms);  // The one that was on its way
    expect(released(150ms) == 0, "no buffer comes back while the game is held");
    expect(at >= before && b2::rt::game_ticks() == at, "the clock stands still");
    b2::rt::hold_game_time(false);
    const u64 after = b2::rt::game_ticks();
    expect(after >= at && after - at < b2::rt::kTicksPerSecond / 20, "the clock goes on from where it was");
    expect(released(100ms) > 0, "and so does the sound");
    expect(b2::rt::game_ticks() > after, "the clock goes on");
    audio(kClose);
    b2::platform::audio_config().muted = true;
}

// The game mixes for the number of channels it is told. Its movie player stops working with other numbers than 2 and 6.
void test_sound_output() {
    b2::platform::audio_config().muted = true;
    std::fill(g_mem.begin(), g_mem.end(), u8{0});
    b2::rt::mem_write<u32>(0x3000, 48000);
    const auto channels = [](u32 chosen, u64 out, u16 asked) {
        b2::platform::audio_config().channels = chosen;
        b2::rt::mem_write<u16>(0x3004, asked);
        CpuContext open{}, count{};
        open.x[0] = count.x[0] = out;
        open.x[2] = 0x3000;
        b2::hle::find_import(kOpen)(open);
        b2::hle::find_import("_ZN2nn5audio23GetAudioOutChannelCountEPKNS0_8AudioOutE")(count);
        return count.x[0];
    };
    constexpr u64 kGame = 0x10d2da80, kMovies = 0xb000000;
    for (const u32 n : {1, 2, 3, 4, 6, 8}) {
        expect(channels(n, kGame, 6) == n, "the game mixes for the chosen speakers");
        expect(channels(n, kGame, 2) == 2, "a sound asked for in stereo stays so");
        expect(channels(n, kMovies, 6) == (n <= 2 ? 2 : 6), "the movie player gets a number that it takes");
    }
    b2::platform::audio_config().channels = 6;
}

}  // namespace

int main() {
    b2::hle::g_trace_hle = false;
    b2::rt::mem_attach_external(g_mem.data(), g_mem.size(), 0);
    b2::hle::register_all_platform();

    test_no_phantom_touch();
    test_motion_sensor_disconnected();
    SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");
    test_sound_output();
    test_closed_audio_forgets_its_buffers(true);
    test_closed_audio_forgets_its_buffers(false);
    test_held_game(true);
    test_held_game(false);
    test_silent_audio_keeps_time(true, "muted sound keeps the right pace");
    SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "no such driver");
    test_silent_audio_keeps_time(false, "sound keeps the right pace without a sound device");

    if (g_failures == 0) {
        std::cout << "[PASS] All b2_hid_tests passed.\n";
        return 0;
    }
    std::cerr << "[FAIL] " << g_failures << " test(s) failed.\n";
    return 1;
}
