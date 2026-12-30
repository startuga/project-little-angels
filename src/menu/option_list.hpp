#pragma once

#include "menu/canvas.hpp"
#include "menu/controls.hpp"
#include "platform/options.hpp"

#include <optional>
#include <vector>

// The game options, in the launcher and in the menu over the game
namespace b2::menu {

inline constexpr Color kBright{0.72f, 0.95f, 1.0f, 1};
inline constexpr Color kDim{0.42f, 0.66f, 0.76f, 1};
inline constexpr Color kGold{0.90f, 0.74f, 0.38f, 1};
inline constexpr Color kSoft{0.80f, 0.85f, 1.0f, 1};

inline constexpr int kTabs = static_cast<int>(platform::Category::Launcher);  // All before it are about the game
platform::Category next_tab(platform::Category tab, bool forward);

// Something that the mouse can use
struct Spot {
    Rect box;
    int index = -1;
    std::optional<Action> action;
    std::optional<platform::Category> tab = {};
};

// Those of one page, without the ones that mean nothing now
std::vector<platform::Option> options_of(platform::Category page, const platform::Settings& settings);
// The value after or before the one it has now. The last one is followed by the first.
const platform::Choice& next_choice(const platform::Option& option, int direction);

struct RowPlaces {
    float left, width;                          // Of the rows
    float label, previous, next, arrow = 50;    // From there: the name, and the arrows on both sides of the value
    float letters = 23;                         // Their size, or less when the rows are many
};
void draw_rows(Canvas& canvas, const std::vector<platform::Option>& options, int selected, float top, float bottom, const RowPlaces& at, std::vector<Spot>& spots);

}  // namespace b2::menu
