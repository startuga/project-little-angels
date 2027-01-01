#pragma once

#include "runtime/cheats.hpp"

#include <string>
#include <string_view>
#include <vector>

// The points of the story where the game can start, as a list to choose from
namespace b2::menu {

struct Point {
    rt::Place place;
    std::string name;
    int area = 0;  // A chapter has up to seven, each with its own map. 0: it has only one.
};

struct Chapter {
    std::string_view name;
    std::vector<Point> points;
};

std::vector<Chapter> chapters_of(const std::vector<rt::Place>& places);  // Without those that have none

// The game only has names for who made it, such as "P216_BTL01_END". Some of their words are in Japanese.
std::string name_of_point(std::string_view text);

}  // namespace b2::menu
