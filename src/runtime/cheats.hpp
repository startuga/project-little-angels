#pragma once

#include "common/types.hpp"

#include <optional>
#include <string>
#include <vector>

namespace b2::rt {

// All off each time the game starts: they are not in the settings file. Only the menu over the game changes them, while the game waits.
struct Cheats {
    bool invincible = false, infinite_health = false, infinite_magic = false, infinite_jumps = false;
    u32 halos = 1;  // Times those that are picked up
    bool operator==(const Cheats&) const = default;
};
extern Cheats g_cheats;

// A point of the story where the game can start
struct Place {
    u32 phase = 0;      // Number of a part of a chapter
    u64 name = 0;       // Where the game has its name
    std::string text;   // That name, such as "P212_PLAZA"
};

// Those of the game, in its order: what it can continue from, and the first point of each chapter. Empty until it has read them.
std::vector<Place> story_places();
std::optional<Place> current_place();  // Nothing in the main menus, the shop or while the game loads
void go_to(const Place& place);        // In the next step of the game. It loses what was not saved.

// For the changes in recomp/game_patches.cpp. Without cheats all of them do nothing.
bool is_invincible(u64 character);
float unhurt_time(u64 character, float original);  // How long nothing takes health away from her, which the game gives her after she is hit
u32 halos_found(u32 original);
std::optional<Place> place_to_go();  // Once for each go_to, when the game can leave where it is
bool cheat_in_step();                // In each step of the game. True when it has to fill the magic.

}  // namespace b2::rt
