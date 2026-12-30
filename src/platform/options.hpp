#pragma once

#include "platform/settings.hpp"

#include <string>
#include <string_view>
#include <vector>

// The settings as a list of things to choose from, for the menus.
namespace b2::platform {

struct ScreenSize {
    u32 width = 0;
    u32 height = 0;
    auto operator<=>(const ScreenSize&) const = default;
};

struct Choice {
    std::string value;  // As it is written in the settings file
    std::string label;  // As it is shown
};

struct Option {
    std::string_view section, key;  // In the settings file
    std::string_view label, help;
    std::vector<Choice> choices;  // Only one when another option leaves nothing to choose
    usize current = 0;  // What the settings have now. It is always one of the choices, also when the user wrote it by hand.
};

// Those that begin with "hdr_" mean nothing while `hdr` is off, and the same with "upscaler_" and `upscaler`.
// `desktop` is the size the monitor has now and `modes` the ones it can change to.
std::vector<Option> list_options(const Settings& settings, u32 monitors, ScreenSize desktop, const std::vector<ScreenSize>& modes);

}  // namespace b2::platform
