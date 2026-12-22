#include "hle/hle_registry.hpp"
#include "runtime/memory.hpp"

#include <algorithm>
#include <iostream>
#include <vector>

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
std::vector<u8> g_mem(0x4000);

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

}  // namespace

int main() {
    b2::hle::g_trace_hle = false;
    b2::rt::mem_attach_external(g_mem.data(), g_mem.size(), 0);
    b2::hle::register_all_platform();

    test_no_phantom_touch();
    test_motion_sensor_disconnected();

    if (g_failures == 0) {
        std::cout << "[PASS] All b2_hid_tests passed.\n";
        return 0;
    }
    std::cerr << "[FAIL] " << g_failures << " test(s) failed.\n";
    return 1;
}
