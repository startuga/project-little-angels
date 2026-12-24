#include "runtime/game_options.hpp"

#include "runtime/memory.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <numbers>
#include <utility>

namespace b2::rt {

GameOptions g_game_options;

namespace {

// Where the game 1.2.0 keeps the addresses of these variables
constexpr u64 kFlags = 0x18668e0;  // u64. Bit 37: a scene or a movie is running
constexpr u64 kCamera = 0x18668f0;  // The main one: its place is a vector at 0x170, what it looks at another at 0x180
constexpr u64 kMovie = 0x18694b0;  // u32. Not 0: it is a movie
constexpr u64 kClock = 0x1867708;  // The step of the game is a float at 0xc8. At 0xdc, sixtieths in a second; at 0xe0, seconds since the last step

u64 variable(u64 pointer) { return mem_read<u64>(g_image_base + pointer); }

// In the flags: scripted shot without control of the character, scene, main menus, end of a chapter and loading screen
constexpr u64 kNotPlaying = u64{1} << 24 | u64{1} << 37 | u64{1} << 58 | u64{1} << 59 | u64{1} << 60;

std::atomic<float> g_wider = 1.0f;  // How many times more is seen now. Only the main camera changes it; several threads read it.

struct Shot {
    float place[3] = {}, direction[3] = {}, angle = 0;
};
Shot g_shot;

Shot shot_of(u64 camera, float angle) {
    Shot s{.angle = angle};
    float length = 0;
    for (int i = 0; i < 3; ++i) {
        s.place[i] = mem_read<float>(camera + 0x170 + 4 * i);
        s.direction[i] = mem_read<float>(camera + 0x180 + 4 * i) - s.place[i];
        length = std::hypot(length, s.direction[i]);
    }
    for (float& d : s.direction) d /= length;
    return s;
}

// False when the picture goes to another shot
bool same_shot(const Shot& a, const Shot& b) {
    float moved = 0, along = 0;
    for (int i = 0; i < 3; ++i) {
        moved = std::hypot(moved, a.place[i] - b.place[i]);
        along += a.direction[i] * b.direction[i];
    }
    return moved < 1.0f && along > 0.98f && std::abs(a.angle - b.angle) < 0.02f;
}

// In what the game keeps of the shadows of a place. The game knows two more zones, which it does not draw.
constexpr u64 kSun = 0x14;  // Metres from the camera, less than 0
constexpr u64 kShadowEnds = 0x18;  // Of each zone, one after the other

// How many times farther a zone ends
float shadow_growth(u64 shadows, int zone) {
    const float end = mem_read<float>(shadows + kShadowEnds + 4), next = mem_read<float>(shadows + kShadowEnds + 8);
    const float reach = std::min(end * g_game_options.shadow_distance, next);  // The zones have to stay in order
    const float growth = reach > end ? reach / end : 1.0f;
    // The first one has the shadow of the character, which keeps at least half of what a larger picture improves
    return zone == 0 ? std::clamp(g_game_options.shadow_resolution / 2.0f, 1.0f, growth) : growth;
}

// How many times larger than in the original each point of the picture is, or 1 if it is smaller
float shadow_coarseness(float growth) { return std::max(1.0f, growth / g_game_options.shadow_resolution); }

}  // namespace

bool scene_running_now() {
    return ((mem_read<u64>(variable(kFlags)) >> 37) & 1) != 0 && mem_read<u32>(variable(kMovie)) == 0;
}

float scene_step(float original) { return scenes_at_60() ? mem_read<float>(variable(kClock) + 0xc8) : original; }

// A step of the game is never shorter than a sixtieth, but some come a little sooner and others a little later. Without this
// only the late ones would count, and in a long scene the picture would get more and more ahead of the sound.
void keep_scene_time() {
    static float behind = 0;  // Sixtieths that the scene still has to move. Less than 0: it is ahead.
    static bool was_scene = false;
    const bool scene = scenes_at_60();
    if (!std::exchange(was_scene, scene) || !scene) {  // The time before the first picture is not of the scene
        behind = 0;
        return;
    }
    // Ahead: what a late picture and those that make up for it can be. Behind: a quarter of a second, more than that is loading.
    constexpr float kMostAhead = 3.0f, kMostBehind = 15.0f;
    const u64 clock = variable(kClock);
    const float wanted = behind + mem_read<float>(clock + 0xe0) * mem_read<float>(clock + 0xdc);
    const float step = std::clamp(wanted, 1.0f, 2.0f);
    behind = std::clamp(wanted - step, -kMostAhead, kMostBehind);
    mem_write<float>(clock + 0xc8, step);
}

u32 scene_base_step(u32 original) {
    if (!scenes_at_60()) return original;
    return scene_step(1.0f) > 1.5f ? 2 : 1;
}

float camera_angle(u64 camera, float original) {
    if (g_game_options.field_of_view == kGameFieldOfView) return original;
    if (camera == variable(kCamera)) {
        const auto half_height = [](float degrees) { return std::tan(degrees * std::numbers::pi_v<float> / 360.0f); };
        const float chosen = half_height(g_game_options.field_of_view) / half_height(kGameFieldOfView);
        const float wanted = (mem_read<u64>(variable(kFlags)) & kNotPlaying) != 0 ? 1.0f : chosen;
        const Shot shot = shot_of(camera, original);
        // Without a cut the change takes half a second, so that the picture does not jump
        const float step = same_shot(shot, g_shot) ? (chosen - 1.0f) / 30.0f : chosen;
        const float now = g_wider.load(std::memory_order_relaxed);
        g_wider.store(now < wanted ? std::min(now + step, wanted) : std::max(now - step, wanted), std::memory_order_relaxed);
        g_shot = shot;
    }
    return seen_angle(original);
}

float seen_angle(float original) {
    const float wider = g_wider.load(std::memory_order_relaxed);
    return wider == 1.0f ? original : 2.0f * std::atan(std::tan(original / 2.0f) * wider);
}

float picture_shape(float original) {
    constexpr float kScreen = 16.0f / 9.0f;
    return std::abs(original - kScreen) < 0.001f ? original * g_game_options.wider : original;
}

void picture_to_interface(u64 point) {
    constexpr float kMiddle = 640.0f;
    if (g_game_options.wider == 1.0f || mem_read<float>(point + 12) <= 0) return;  // Behind the camera there is no place
    mem_write<float>(point, kMiddle + (mem_read<float>(point) - kMiddle) * g_game_options.wider);
}

float shadow_reach(u64 shadows, int zone) { return mem_read<float>(shadows + kShadowEnds + 4 * zone) * shadow_growth(shadows, zone); }

float sun_place(u64 shadows, float original) {
    return original + std::copysign(shadow_reach(shadows, 1) - mem_read<float>(shadows + kShadowEnds + 4), original);
}

void shadow_edges(u64 shadows, u64 values) {
    if (g_game_options.shadow_distance == 1.0f) return;
    for (int zone = 0; zone < 2; ++zone) {
        const float growth = shadow_growth(shadows, zone);
        mem_write<float>(values + 4 * zone, mem_read<float>(values + 4 * zone) * shadow_coarseness(growth) / growth);
    }
}

void shadow_margins(u64 shadows, u64 values) {
    if (g_game_options.shadow_distance == 1.0f) return;
    // What the picture covers from the front to the back: as much behind the camera as the sun is before it, and the zone
    const auto depth = [](float sun, float end) { return 2.0f * std::abs(sun) + 1.4f * end; };
    const float sun = mem_read<float>(shadows + kSun);
    for (int zone = 0; zone < 2; ++zone) {
        const float end = mem_read<float>(shadows + kShadowEnds + 4 * zone), growth = shadow_growth(shadows, zone);
        const float covers = depth(sun_place(shadows, sun), end * growth) / depth(sun, end);
        mem_write<float>(values + 4 * zone, mem_read<float>(values + 4 * zone) * shadow_coarseness(growth) / covers);
    }
}

}  // namespace b2::rt
