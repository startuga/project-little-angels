#pragma once

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_gamepad.h>

#include <optional>
#include <string>

// What the keyboard and the controllers do in the menus
namespace b2::menu {

enum class Action { Up, Down, Left, Right, Ok, Back, PreviousTab, NextTab, OtherMenu };

// What the last used device calls the buttons
struct Buttons {
    std::string ok = "Enter", back = "Esc", previous_tab = "Q", next_tab = "E";
    std::string other_menu;  // Only of a controller. On the keyboard each menu over the game has its own key.
    bool gamepad = false;
    bool operator==(const Buttons&) const = default;
};
Buttons buttons_of(SDL_Gamepad* gamepad);

// The same buttons as in the menus of the game. The directions are in held_direction, because they repeat.
std::optional<Action> action_of(SDL_GamepadButton button);
std::optional<Action> action_of(const SDL_KeyboardEvent& key);
std::optional<Action> held_direction();  // On any controller that is open

// Turns a direction that is held, on the stick or the pad, into repeated steps
class Repeater {
public:
    std::optional<Action> step(std::optional<Action> held, double now);

private:
    std::optional<Action> held_;
    double next_ = 0;
};

}  // namespace b2::menu
