#pragma once

#include "common/types.hpp"

#include <memory>
#include <string_view>

struct HWND__;

// Draws the launcher and the menu over the game with Direct2D, which is part of Windows. The look follows the menus of the game, but
// everything is drawn here with lines, gradients and the fonts of Windows: no picture or font comes from the game.
namespace b2::menu {

// All positions are in a space of 1280x720, whatever the size of the window or picture.
inline constexpr float kWidth = 1280.0f;
inline constexpr float kHeight = 720.0f;

struct Rect {
    float x = 0, y = 0, w = 0, h = 0;
    bool contains(float px, float py) const { return px >= x && px < x + w && py >= y && py < y + h; }
};

struct Color {
    float r = 1, g = 1, b = 1, a = 1;
};

enum class Align { Left, Center, Right };

struct TextStyle {
    float size = 24;
    Color color{0.80f, 0.90f, 1.0f, 1.0f};
    Align align = Align::Left;
    float spacing = 0;      // Added after every letter
    bool shorten = false;   // One line that ends in "..." when it does not fit
    float smallest = 0;     // Above 0: the letters shrink down to this size until the text fits
};

class Canvas {
public:
    explicit Canvas(HWND__* window);  // Throws std::runtime_error when Windows cannot draw, as all the rest
    Canvas();                         // Without a window
    ~Canvas();

    void begin(double seconds);  // Paints the background; `seconds` moves what is animated
    void end();                  // Shows the picture and waits for the monitor

    // Without a window: a picture with only this part of the space and nothing behind it, `scale` pixels for each unit
    struct Size {
        u32 width = 0, height = 0;
        bool operator==(const Size&) const = default;
    };
    static Size size_of(const Rect& part, float scale);
    void begin(double seconds, const Rect& part, float scale);
    void end(u8* pixels);  // Blue, green, red and opacity, with the colors already multiplied by it. One row right after the other.

    // From the pixels of the window to the 1280x720 space
    float x_of(float pixel) const;
    float y_of(float pixel) const;

    void text(std::string_view text, const Rect& box, const TextStyle& style);  // Centered vertically
    float text_width(std::string_view text, const TextStyle& style);

    // An entry of the main menu. `focus` goes from 0 (far away, blurred) to 1 (selected, bright).
    void menu_entry(std::string_view text, float center_y, float size, float focus, float opacity);
    void page_title(std::string_view text);
    void panel(const Rect& box);  // Dark glass over the game
    void line(const Rect& box, float opacity);
    void row(const Rect& box, bool selected);
    void row_number(int number, float center_x, float center_y, bool selected);
    void arrow(float center_x, float center_y, bool to_right, float opacity);
    void magic_circle(float center_x, float center_y, float diameter, float opacity);
    void progress_ring(float center_x, float center_y, float diameter, float fraction);
    void cloud(const Rect& box);  // Behind the messages
    void hint_band(float left);
    void round_button(std::string_view label, float center_x, float center_y);
    void key(std::string_view label, const Rect& box);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace b2::menu
