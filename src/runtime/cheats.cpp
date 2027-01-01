#include "runtime/cheats.hpp"

#include "runtime/game_options.hpp"
#include "runtime/memory.hpp"

#include <algorithm>
#include <mutex>
#include <utility>

namespace b2::rt {

Cheats g_cheats;

namespace {

// Where the game 1.2.0 keeps the addresses of these variables
constexpr u64 kRecord = 0x18668d0;  // What the player has
constexpr u64 kStage = 0x18668f8;   // What is running. At 0x8 what it does, at 0x30 the character of the player
constexpr u64 kStory = 0x18669e8;   // At 0x2c where it is, as the number of a phase, and its name at 0x34. At 0x1d0 all phases, and how many at 0x1d8

constexpr u32 kRunning = 1;  // What the stage does. Any other number: it is leaving, or loading another

// In a character
constexpr u64 kNumber = 0xf80;  // u32. 0: the first player
constexpr u64 kJumps[] = {0x4ebc, 0x4ec0};  // u32. Since she left the ground. With 2 she cannot jump again.

// In the record
constexpr u64 kSavedHealth = 0xa460, kFullHealth = 0xa464;  // i32. What she had where the game last saved, and the most she can have.
constexpr u64 kClimax = 0xa504;  // u32. Not 0: Umbran Climax, which ends when there is no magic

// A phase takes 32 bytes, with its number first, its points at 0x10 and how many at 0x18. A point takes 24, with its name first and at 16
// whether the game can continue from there.
constexpr u64 kPhaseSize = 32, kPointSize = 24;
constexpr u32 kFirstPhase = 0x110, kLastPhase = 0x720;  // Of the story
constexpr u32 kTrialPhase = 0x121;  // Another copy of 0x120, for who made the game
// The first point of each chapter is a scene, and the game only goes there from its map. Two chapters start at a point like the others.
constexpr u32 kChapterStarts[] = {0x110, 0x120, 0x212, 0x230, 0x240, 0x24b, 0x262, 0x340, 0x430, 0x510, 0x560, 0x580, 0x620, 0x640, 0x670, 0x710};

u64 variable(u64 pointer) { return mem_read<u64>(g_image_base + pointer); }

std::string text_at(u64 address) {
    std::string out;
    while (out.size() < 64) {
        const char c = static_cast<char>(mem_read<u8>(address + out.size()));
        if (c == 0) break;
        out += c;
    }
    return out;
}

bool is_story(u32 phase) { return phase >= kFirstPhase && phase <= kLastPhase && phase != kTrialPhase; }

bool is_first_player(u64 character) { return mem_read<u32>(character + kNumber) == 0; }

std::mutex g_place_mtx;  // The menu is not in the thread that moves the game
std::optional<Place> g_wanted;

}  // namespace

std::vector<Place> story_places() {
    std::vector<Place> out;
    const u64 story = g_image_base ? variable(kStory) : 0;
    const u64 phases = story ? mem_read<u64>(story + 0x1d0) : 0;
    const u32 count = phases ? mem_read<u32>(story + 0x1d8) : 0;
    for (u32 i = 0; i < count; ++i) {
        const u64 entry = phases + kPhaseSize * i;
        const u32 phase = mem_read<u32>(entry);
        if (!is_story(phase)) continue;
        const u64 points = mem_read<u64>(entry + 0x10);
        for (u32 j = 0; j < mem_read<u32>(entry + 0x18); ++j) {
            const u64 point = points + kPointSize * j;
            const bool first = j == 0 && std::ranges::find(kChapterStarts, phase) != std::end(kChapterStarts);
            if (!first && mem_read<u32>(point + 16) == 0) continue;
            Place place{.phase = phase, .name = mem_read<u64>(point), .text = {}};
            place.text = text_at(place.name);
            if (!place.text.starts_with("TEST_")) out.push_back(std::move(place));
        }
    }
    return out;
}

std::optional<Place> current_place() {
    const u64 story = g_image_base ? variable(kStory) : 0, stage = story ? variable(kStage) : 0;
    if (!stage || mem_read<u32>(stage + 0x8) != kRunning) return std::nullopt;
    const u32 phase = mem_read<u32>(story + 0x2c);
    if (!is_story(phase)) return std::nullopt;
    return Place{.phase = phase, .name = story + 0x34, .text = text_at(story + 0x34)};
}

void go_to(const Place& place) {
    std::lock_guard lock(g_place_mtx);
    g_wanted = place;
}

std::optional<Place> place_to_go() {
    std::lock_guard lock(g_place_mtx);
    if (!g_wanted || !current_place()) return std::nullopt;  // In the menus the game would still go where they send it
    // She arrives with the health of the last save, which may be low. In Chapter XII it is half of it at most.
    const u64 record = variable(kRecord);
    mem_write<u32>(record + kSavedHealth, mem_read<u32>(record + kFullHealth));
    return std::exchange(g_wanted, std::nullopt);
}

bool is_invincible(u64 character) { return g_cheats.invincible && is_first_player(character); }

float unhurt_time(u64 character, float original) {
    return (g_cheats.infinite_health || g_cheats.invincible) && is_first_player(character) ? std::max(original, 1.0f) : original;
}

u32 halos_found(u32 original) { return original * g_cheats.halos; }

bool cheat_in_step() {
    if (g_cheats.infinite_jumps) {
        // With 1 the next one is the second jump, which has the wings
        if (const u64 character = mem_read<u64>(variable(kStage) + 0x30)) {
            for (const u64 jumps : kJumps) {
                if (mem_read<u32>(character + jumps) > 1) mem_write<u32>(character + jumps, 1);
            }
        }
    }
    if (!g_cheats.infinite_magic || !playing_now()) return false;
    const u64 record = variable(kRecord);
    return record && mem_read<u32>(record + kClimax) == 0;
}

}  // namespace b2::rt
