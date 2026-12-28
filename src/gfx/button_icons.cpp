#include "gfx/button_icons.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <span>
#include <string_view>

namespace b2::gfx {

namespace {

using platform::ButtonSet;
using rt::ButtonSign;

// All sizes are in pixels of the picture of the game, from the top left corner of the icon
struct Point {
    float x = 0, y = 0;
};
Point operator+(Point a, Point b) { return {a.x + b.x, a.y + b.y}; }
Point operator-(Point a, Point b) { return {a.x - b.x, a.y - b.y}; }
Point operator*(Point a, float k) { return {a.x * k, a.y * k}; }
float dot(Point a, Point b) { return a.x * b.x + a.y * b.y; }
float length(Point a) { return std::hypot(a.x, a.y); }
Point quarter_turns(Point p, u32 n) {  // To the right
    for (; n > 0; --n) p = {-p.y, p.x};
    return p;
}

struct Box {
    float x = 0, y = 0, w = 0, h = 0;
    Point middle() const { return {x + w / 2, y + h / 2}; }
};
Box in_the_middle(Point middle, float w, float h) { return {middle.x - w / 2, middle.y - h / 2, w, h}; }

struct Color {
    float r = 0, g = 0, b = 0;
};
constexpr Color color(u32 rgb) {
    return {static_cast<float>(rgb >> 16 & 0xff) / 255, static_cast<float>(rgb >> 8 & 0xff) / 255, static_cast<float>(rgb & 0xff) / 255};
}
Color mix(Color a, Color b, float t) { return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t}; }

constexpr Color kOutline = color(0x3F454E), kInk = color(0x2E333B), kLit = color(0xF2B21C), kWhite = color(0xFFFFFF);
constexpr Color kFaceTop = color(0xF2F5F9), kFaceLow = color(0xA3ACB8), kEdgeLow = color(0x7E8793);

// Distances to the edge of a shape: less than 0 is inside
float to_box(Point p, const Box& b, float radius) {
    const Point m = b.middle();
    const Point d{std::abs(p.x - m.x) - b.w / 2 + radius, std::abs(p.y - m.y) - b.h / 2 + radius};
    return std::min(std::max(d.x, d.y), 0.0f) + length({std::max(d.x, 0.0f), std::max(d.y, 0.0f)}) - radius;
}
float to_disc(Point p, Point middle, float radius) { return length(p - middle) - radius; }
float to_line(Point p, Point a, Point b) {
    const Point along = b - a, from = p - a;
    const float size = dot(along, along);
    return length(from - along * (size > 0 ? std::clamp(dot(from, along) / size, 0.0f, 1.0f) : 0.0f));
}
float to_triangle(Point p, const std::array<Point, 3>& t) {
    float nearest = 1e9f;
    bool inside = true;
    const Point e0 = t[1] - t[0], e1 = t[2] - t[0];
    const float turn = e0.x * e1.y - e0.y * e1.x;
    for (u32 i = 0; i < 3; ++i) {
        const Point a = t[i], b = t[(i + 1) % 3];
        nearest = std::min(nearest, to_line(p, a, b));
        inside = inside && ((b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x)) * turn >= 0;
    }
    return inside ? -nearest : nearest;
}

class Canvas {
public:
    // `across` is the width for what draws in it
    Canvas(u32 width, u32 height, u32 times, float across)
        : width_(width * times), height_(height * times), times_(static_cast<float>(width_) / across), pixels_(width_ * height_) {}

    Box box() const { return {0, 0, static_cast<float>(width_) / times_, static_cast<float>(height_) / times_}; }

    // `distance` takes a point, and `paint` too
    template <typename Distance, typename Paint>
    void fill(const Distance& distance, const Paint& paint) {
        for (u32 y = 0; y < height_; ++y) {
            for (u32 x = 0; x < width_; ++x) {
                const Point p{(static_cast<float>(x) + 0.5f) / times_, (static_cast<float>(y) + 0.5f) / times_};
                const float covered = std::clamp(0.5f - distance(p) * times_, 0.0f, 1.0f);
                if (covered == 0) continue;
                Pixel& d = pixels_[y * width_ + x];
                const float all = covered + d.a * (1 - covered);
                d.color = mix(d.color, paint(p), covered / all);
                d.a = all;
            }
        }
    }
    template <typename Distance>
    void fill(const Distance& distance, Color c) {
        fill(distance, [c](Point) { return c; });
    }

    std::vector<u8> bytes() const {
        std::vector<u8> out;
        out.reserve(pixels_.size() * 4);
        for (const Pixel& p : pixels_) {
            for (const float v : {p.color.r, p.color.g, p.color.b, p.a}) out.push_back(static_cast<u8>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255)));
        }
        return out;
    }

private:
    struct Pixel {
        Color color = kOutline;  // Also where nothing is drawn, or the edges would get another colour when they are smoothed
        float a = 0;
    };
    u32 width_, height_;
    float times_;
    std::vector<Pixel> pixels_;
};

// The letters, as the lines that a pen follows. A capital goes from 0 at the top to 1 at the bottom.
struct Letter {
    float width = 0;
    std::vector<std::vector<Point>> lines;

    Letter& line(std::vector<Point> points) {
        lines.push_back(std::move(points));
        return *this;
    }
    // Part of an ellipse, in degrees: 0 is at the right and 90 at the bottom
    Letter& curve(Point middle, float rx, float ry, float from, float to) {
        const u32 steps = std::max(2u, static_cast<u32>(std::abs(to - from) / 15));
        std::vector<Point> points;
        for (u32 i = 0; i <= steps; ++i) {
            const float a = (from + (to - from) * static_cast<float>(i) / static_cast<float>(steps)) * std::numbers::pi_v<float> / 180;
            points.push_back({middle.x + rx * std::cos(a), middle.y + ry * std::sin(a)});
        }
        return line(std::move(points));
    }
};

Letter letter(char c) {
    const auto of = [](float width) { return Letter{width, {}}; };
    constexpr float kLowTop = 0.3f, kLowMiddle = 0.65f, kLowHalf = 0.35f;  // Of small letters
    switch (c) {
        case 'A': return of(0.74f).line({{0, 1}, {0.37f, 0}, {0.74f, 1}}).line({{0.13f, 0.67f}, {0.61f, 0.67f}});
        case 'B': return of(0.56f).line({{0.29f, 0.47f}, {0, 0.47f}, {0, 0}, {0.27f, 0}}).curve({0.27f, 0.235f}, 0.235f, 0.235f, -90, 90)
                         .line({{0, 0.47f}, {0, 1}, {0.29f, 1}}).curve({0.29f, 0.735f}, 0.27f, 0.265f, -90, 90);
        case 'D': return of(0.66f).line({{0.18f, 1}, {0, 1}, {0, 0}, {0.18f, 0}}).curve({0.18f, 0.5f}, 0.48f, 0.5f, -90, 90);
        case 'E': return of(0.50f).line({{0.5f, 0}, {0, 0}, {0, 1}, {0.5f, 1}}).line({{0, 0.49f}, {0.44f, 0.49f}});
        case 'F': return of(0.48f).line({{0.48f, 0}, {0, 0}, {0, 1}}).line({{0, 0.51f}, {0.42f, 0.51f}});
        case 'I': return of(0).line({{0, 0}, {0, 1}});
        case 'L': return of(0.46f).line({{0, 0}, {0, 1}, {0.46f, 1}});
        case 'Q': return of(0.84f).curve({0.42f, 0.5f}, 0.42f, 0.5f, 0, 360).line({{0.52f, 0.8f}, {0.84f, 1.12f}});
        case 'R': return of(0.60f).line({{0, 1}, {0, 0}, {0.28f, 0}}).curve({0.28f, 0.27f}, 0.27f, 0.27f, -90, 90).line({{0, 0.54f}, {0.28f, 0.54f}, {0.6f, 1}});
        case 'S': return of(0.52f).curve({0.27f, 0.245f}, 0.245f, 0.245f, 325, 90).curve({0.255f, 0.745f}, 0.265f, 0.255f, -90, 145);
        case 'T': return of(0.64f).line({{0, 0}, {0.64f, 0}}).line({{0.32f, 0}, {0.32f, 1}});
        case 'W': return of(1.04f).line({{0, 0}, {0.26f, 1}, {0.52f, 0.12f}, {0.78f, 1}, {1.04f, 0}});
        case 'X': return of(0.68f).line({{0, 0}, {0.68f, 1}}).line({{0.68f, 0}, {0, 1}});
        case 'Y': return of(0.68f).line({{0, 0}, {0.34f, 0.52f}, {0.68f, 0}}).line({{0.34f, 0.52f}, {0.34f, 1}});
        case '1': return of(0.27f).line({{0, 0.2f}, {0.27f, 0}, {0.27f, 1}});
        case '2': return of(0.54f).curve({0.26f, 0.27f}, 0.25f, 0.27f, 195, 395).line({{0.465f, 0.425f}, {0, 1}, {0.54f, 1}});
        case ',': return of(0.16f).line({{0.16f, 0.36f}, {0.12f, 0.56f}, {0, 0.72f}});
        case 'a': return of(0.46f).curve({0.23f, kLowMiddle}, 0.23f, kLowHalf, 0, 360).line({{0.46f, kLowTop}, {0.46f, 1}});
        case 'b': return of(0.48f).curve({0.24f, kLowMiddle}, 0.24f, kLowHalf, 0, 360).line({{0, -0.05f}, {0, 1}});
        case 'c': return of(0.42f).curve({0.24f, kLowMiddle}, 0.24f, kLowHalf, 315, 45);
        case 'e': return of(0.48f).line({{0, 0.63f}, {0.48f, 0.63f}}).curve({0.24f, kLowMiddle}, 0.24f, kLowHalf, 357, 48);
        case 'f': return of(0.30f).line({{0.12f, 1}, {0.12f, 0.17f}}).curve({0.31f, 0.17f}, 0.19f, 0.21f, 180, 270).line({{0, kLowTop}, {0.3f, kLowTop}});
        case 'h': return of(0.44f).line({{0, -0.05f}, {0, 1}}).curve({0.22f, 0.55f}, 0.22f, 0.25f, 180, 360).line({{0.44f, 0.55f}, {0.44f, 1}});
        case 'i': return of(0).line({{0, kLowTop}, {0, 1}}).line({{0, 0.01f}, {0, 0.01f}});
        case 'l': return of(0).line({{0, -0.05f}, {0, 1}});
        case 'n': return of(0.44f).line({{0, kLowTop}, {0, 1}}).curve({0.22f, 0.55f}, 0.22f, 0.25f, 180, 360).line({{0.44f, 0.55f}, {0.44f, 1}});
        case 'p': return of(0.48f).curve({0.24f, kLowMiddle}, 0.24f, kLowHalf, 0, 360).line({{0, kLowTop}, {0, 1.32f}});
        case 's': return of(0.36f).curve({0.185f, 0.47f}, 0.17f, 0.17f, 325, 90).curve({0.175f, 0.82f}, 0.185f, 0.18f, -90, 145);
        case 't': return of(0.31f).line({{0.12f, 0.06f}, {0.12f, 0.8f}}).curve({0.31f, 0.8f}, 0.19f, 0.2f, 180, 90).line({{0, kLowTop}, {0.31f, kLowTop}});
        default: return {};
    }
}

constexpr float kPen = 0.185f;  // How thick the lines are, for a capital of 1

// `height` is that of a capital. The word gets smaller if it is wider than `widest`.
void write(Canvas& canvas, std::string_view word, Point middle, float height, float widest, Color c) {
    constexpr float kBetween = 0.28f;
    std::vector<std::array<Point, 2>> lines;
    float width = 0;
    for (const char character : word) {
        const Letter l = letter(character);
        for (const auto& points : l.lines) {
            for (usize i = 1; i < points.size(); ++i) lines.push_back({points[i - 1] + Point{width, 0}, points[i] + Point{width, 0}});
        }
        width += l.width + kBetween;
    }
    width -= kBetween;
    const float size = std::min(height / (1 + kPen), widest / (width + kPen));
    const Point corner = middle - Point{width / 2, 0.5f} * size;
    const Box all = in_the_middle(middle, (width + 2 * kPen) * size, 2 * size);  // With what goes below the line
    canvas.fill([&](Point p) {
        const float outside = to_box(p, all, 0);
        if (outside > 1) return outside;
        const Point at = (p - corner) * (1 / size);
        float nearest = 1e9f;
        for (const auto& [a, b] : lines) nearest = std::min(nearest, to_line(at, a, b));
        return (nearest - kPen / 2) * size;
    }, c);
}

// A button seen from above: a dark line around it, a border with light from above, and its face. `thick` makes them thinner for
// a small one.
template <typename Distance>
void plate(Canvas& canvas, const Distance& distance, const Box& box, float thick = 1, bool lit = false) {
    const auto from_above = [&box](Color top, Color low) {
        return [&box, top, low](Point p) { return mix(top, low, std::clamp((p.y - box.y) / box.h, 0.0f, 1.0f)); };
    };
    canvas.fill(distance, kOutline);
    canvas.fill([&](Point p) { return distance(p) + 1.3f * thick; }, from_above(kWhite, kEdgeLow));
    canvas.fill([&](Point p) { return distance(p) + 2.7f * thick; }, lit ? from_above(color(0xFFF3A0), color(0xE8B820)) : from_above(kFaceTop, kFaceLow));
}

void key(Canvas& canvas, const Box& box, bool lit = false) {
    plate(canvas, [&](Point p) { return to_box(p, box, box.h * 0.2f); }, box, box.h / 30, lit);
}

void key_with(Canvas& canvas, std::string_view word, float width, float height, float letters) {
    const Box box = in_the_middle(canvas.box().middle(), width, height);
    key(canvas, box);
    write(canvas, word, box.middle(), height * letters, width * 0.78f, kInk);
}

enum Arms : u32 { kUp = 1, kRight = 2, kDown = 4, kLeft = 8 };

// W A S D or the arrows, as they are on a keyboard. `lit` are Arms.
void four_keys(Canvas& canvas, std::string_view letters, u32 lit, float size, Point middle) {
    const Point places[] = {{0, -0.5f}, {1, 0.5f}, {0, 0.5f}, {-1, 0.5f}};
    for (u32 i = 0; i < 4; ++i) {
        const Box box = in_the_middle(middle + places[i] * size, size * 0.96f, size * 0.96f);
        key(canvas, box, (lit >> i & 1) != 0);
        if (!letters.empty()) {
            write(canvas, letters.substr(i, 1), box.middle(), box.h * 0.5f, box.w * 0.68f, kInk);
            continue;
        }
        const float a = box.w * 0.2f;
        const std::array<Point, 3> arrow = {box.middle() + quarter_turns({0, -a}, i), box.middle() + quarter_turns({a, a * 0.8f}, i),
                                            box.middle() + quarter_turns({-a, a * 0.8f}, i)};
        canvas.fill([&](Point p) { return to_triangle(p, arrow); }, kInk);
    }
}

enum class MousePart { None, Left, Right };

void mouse(Canvas& canvas, MousePart lit, float width, float height, Point middle) {
    const Box box = in_the_middle(middle, width, height);
    const Box face = in_the_middle(middle, width - 2.8f, height - 2.8f);
    const float buttons = face.y + face.h * 0.42f;  // Where they end
    const auto to_face = [&](Point p) { return to_box(p, face, face.w * 0.48f); };
    canvas.fill([&](Point p) { return to_box(p, box, box.w * 0.48f); }, kOutline);
    canvas.fill(to_face, [&](Point p) { return mix(color(0xF6F8FB), kFaceLow, std::clamp((p.y - face.y) / face.h, 0.0f, 1.0f)); });
    if (lit != MousePart::None) {
        canvas.fill([&](Point p) { return std::max({to_face(p), p.y - buttons, lit == MousePart::Left ? p.x - middle.x : middle.x - p.x}); }, kLit);
    }
    canvas.fill([&](Point p) {
        return std::max(to_face(p), std::min(to_line(p, {face.x, buttons}, {face.x + face.w, buttons}), to_line(p, {middle.x, face.y}, {middle.x, buttons})) - 0.6f);
    }, kOutline);
    const Box wheel{middle.x - 1.9f, face.y + face.h * 0.1f, 3.8f, face.h * 0.24f};
    canvas.fill([&](Point p) { return to_box(p, wheel, 1.9f) - 0.55f; }, kOutline);
    canvas.fill([&](Point p) { return to_box(p, wheel, 1.9f) + 0.55f; }, color(0xE4E8EE));
}

void moving_mouse(Canvas& canvas, Point middle) {
    mouse(canvas, MousePart::None, 16, 22, middle);
    for (u32 i = 0; i < 4; ++i) {
        const float away = i % 2 == 0 ? 13.2f : 12.6f;
        const std::array<Point, 3> arrow = {middle + quarter_turns({0, -away - 2.4f}, i), middle + quarter_turns({2.5f, -away + 1.2f}, i),
                                            middle + quarter_turns({-2.5f, -away + 1.2f}, i)};
        canvas.fill([&](Point p) { return to_triangle(p, arrow) - 0.8f; }, kOutline);
        canvas.fill([&](Point p) { return to_triangle(p, arrow); }, kWhite);
    }
}

// Goes around what is below it
void turn_arrow(Canvas& canvas) {
    const float width = canvas.box().w;
    const Point middle{width / 2, 7.5f};
    const float rx = width / 2 - 5, ry = 5;
    const Letter path = Letter{}.curve(middle, rx, ry, 150, 375);
    const Point end = path.lines[0].back();
    const std::array<Point, 3> head = {end + Point{-3.4f, -1.2f}, end + Point{3.2f, -1.2f}, end + Point{-0.6f, 4.0f}};
    const auto distance = [&](Point p) {
        float nearest = 1e9f;
        for (usize i = 1; i < path.lines[0].size(); ++i) nearest = std::min(nearest, to_line(p, path.lines[0][i - 1], path.lines[0][i]));
        return std::min(nearest - 0.9f, to_triangle(p, head));
    };
    canvas.fill([&](Point p) { return distance(p) - 0.9f; }, kOutline);
    canvas.fill(distance, kWhite);
}

Box round_button(Canvas& canvas, float size) {
    const Box box = in_the_middle(canvas.box().middle(), size, size);
    plate(canvas, [&](Point p) { return to_disc(p, box.middle(), size / 2); }, box);
    return box;
}

void round_letter(Canvas& canvas, char c, u32 rgb) { write(canvas, {&c, 1}, round_button(canvas, 29).middle(), 14.5f, 20, color(rgb)); }

enum class Shape { Cross, Circle, Square, Triangle };

void round_shape(Canvas& canvas, Shape shape, u32 rgb) {
    const Point m = round_button(canvas, 29).middle();
    constexpr float kHalfLine = 1.35f;
    canvas.fill([&](Point p) {
        const auto lines = [&](std::span<const Point> points) {
            float nearest = 1e9f;
            for (usize i = 0; i < points.size(); ++i) nearest = std::min(nearest, to_line(p, m + points[i], m + points[(i + 1) % points.size()]));
            return nearest - kHalfLine;
        };
        constexpr float x = 5.6f, s = 5.7f, t = 7.2f;
        switch (shape) {
            case Shape::Cross: return std::min(to_line(p, m + Point{-x, -x}, m + Point{x, x}), to_line(p, m + Point{-x, x}, m + Point{x, -x})) - kHalfLine;
            case Shape::Circle: return std::abs(to_disc(p, m, 6.3f)) - kHalfLine;
            case Shape::Square: return lines(std::array<Point, 4>{{{-s, -s}, {s, -s}, {s, s}, {-s, s}}});
            case Shape::Triangle: return lines(std::array<Point, 3>{{{0, -t * 0.95f}, {t * 0.92f, t * 0.58f}, {-t * 0.92f, t * 0.58f}}});
        }
        return 1e9f;
    }, color(rgb));
}

void bumper(Canvas& canvas, std::string_view word) {
    const Box box = in_the_middle(canvas.box().middle(), 50, 23);
    plate(canvas, [&](Point p) { return to_box(p, box, 6); }, box);
    write(canvas, word, box.middle(), 12, 40, kInk);
}

void trigger(Canvas& canvas, std::string_view word) {
    const Box box = in_the_middle(canvas.box().middle(), 34, 28);
    const float middle = box.middle().y;
    plate(canvas, [&](Point p) { return to_box(p, box, p.y < middle ? 9.0f : 3.0f); }, box);
    write(canvas, word, box.middle() + Point{0, 0.5f}, 13, 27, kInk);
}

// The arms of the cross of a controller, with the ones to press lit
void cross(Canvas& canvas, u32 lit) {
    const Point m = canvas.box().middle();
    constexpr float kLong = 14.5f, kWide = 4.9f;
    const Box box = in_the_middle(m, 2 * kLong, 2 * kLong);
    plate(canvas, [&](Point p) {
        return std::min(to_box(p, in_the_middle(m, 2 * kLong, 2 * kWide), 1.2f), to_box(p, in_the_middle(m, 2 * kWide, 2 * kLong), 1.2f));
    }, box, 0.8f);
    for (u32 i = 0; i < 4; ++i) {
        if ((lit >> i & 1) == 0) continue;
        canvas.fill([&](Point p) {
            const Point q = quarter_turns(p - m, 4 - i);  // As if it were the arm at the top, which ends in a point
            constexpr float kHalf = kWide - 2.2f;
            return std::max({std::abs(q.x) - kHalf, -kLong + 2.4f - q.y, (q.y + kWide - kHalf + std::abs(q.x)) * std::numbers::sqrt2_v<float> / 2});
        }, kLit);
    }
}

enum class MenuButton { Lines, Windows, PillWithLines, PillWithRays };  // Menu and View of an Xbox, Options and Share of a PlayStation

void menu_button(Canvas& canvas, MenuButton which) {
    const bool pill = which == MenuButton::PillWithLines || which == MenuButton::PillWithRays;
    const Point m = canvas.box().middle();
    if (pill) {
        const Box box = in_the_middle(m, 15, 25);
        plate(canvas, [&](Point p) { return to_box(p, box, 7.5f); }, box, 0.8f);
    } else {
        round_button(canvas, 26);
    }
    if (which == MenuButton::Windows) {
        const Box back = in_the_middle(m + Point{-1.9f, -1.8f}, 7.4f, 6.4f), front = in_the_middle(m + Point{1.9f, 1.8f}, 7.4f, 6.4f);
        const auto frame = [&](const Box& b) { return [&b](Point p) { return std::abs(to_box(p, b, 0.8f)) - 0.75f; }; };
        canvas.fill(frame(back), kInk);
        canvas.fill([&](Point p) { return to_box(p, front, 0.8f); }, color(0xD0D6DE));
        canvas.fill(frame(front), kInk);
        return;
    }
    if (which == MenuButton::PillWithRays) {
        canvas.fill([&](Point p) {
            return std::min({to_line(p, m + Point{0, -0.4f}, m + Point{0, 5}), to_line(p, m + Point{0, -3.4f}, m + Point{0, -6}),
                             to_line(p, m + Point{-2.4f, -2.2f}, m + Point{-3.8f, -4.6f}), to_line(p, m + Point{2.4f, -2.2f}, m + Point{3.8f, -4.6f})}) - 0.7f;
        }, kInk);
        return;
    }
    const float half = pill ? 3.2f : 5.0f, apart = pill ? 3.6f : 4.0f;
    canvas.fill([&](Point p) {
        float nearest = 1e9f;
        for (const float y : {-apart, 0.0f, apart}) nearest = std::min(nearest, to_line(p, m + Point{-half, y}, m + Point{half, y}));
        return nearest - 0.85f;
    }, kInk);
}

void tilted_stick(Canvas& canvas, bool up) {
    const float x = canvas.box().middle().x, y = up ? 19.0f : 13.5f;
    const Box neck{x - 5, y + 4, 10, 12.5f}, top = in_the_middle({x, y}, 25, 22);
    plate(canvas, [&](Point p) { return to_box(p, neck, 3); }, neck, 0.8f);
    plate(canvas, [&](Point p) { return to_box(p, top, 10.9f); }, top, 0.8f);
    write(canvas, "L", top.middle(), 11, 12, kInk);
    const float tip = up ? 1.5f : 36.5f, base = up ? 6.0f : 32.0f;
    const std::array<Point, 3> arrow = {Point{x, tip}, Point{x + 4.5f, base}, Point{x - 4.5f, base}};
    canvas.fill([&](Point p) { return to_triangle(p, arrow) - 0.9f; }, kOutline);
    canvas.fill([&](Point p) { return to_triangle(p, arrow); }, kWhite);
}
bool is_tilted_stick(ButtonSign s) { return s == ButtonSign::LeftStickUp || s == ButtonSign::LeftStickDown; }

u32 arms_of(ButtonSign s) {
    switch (s) {
        case ButtonSign::CrossUpDown: return kUp | kDown;
        case ButtonSign::CrossLeftRight: return kLeft | kRight;
        case ButtonSign::CrossUp: return kUp;
        case ButtonSign::CrossDown: return kDown;
        case ButtonSign::CrossLeft: return kLeft;
        case ButtonSign::CrossRight: return kRight;
        default: return 0;
    }
}
bool is_cross(ButtonSign s) { return s >= ButtonSign::Cross && s <= ButtonSign::CrossRight; }

// What each key does is in platform/host_input.cpp
bool draw_keyboard(Canvas& canvas, ButtonSign s) {
    constexpr std::string_view kWalk = "WDSA";
    constexpr float kArrow = 10.4f;
    const Point m = canvas.box().middle();
    if (is_cross(s)) {
        four_keys(canvas, {}, arms_of(s), kArrow, m);
        return true;
    }
    switch (s) {
        case ButtonSign::B: case ButtonSign::FightB: key_with(canvas, "Space", 31, 24, 0.40f); return true;
        case ButtonSign::A: case ButtonSign::FightA: mouse(canvas, MousePart::Right, 20, 29, m); return true;
        case ButtonSign::X: case ButtonSign::FightX: mouse(canvas, MousePart::Left, 20, 29, m); return true;
        case ButtonSign::Y: key_with(canvas, "E", 27, 27, 0.48f); return true;
        case ButtonSign::R: key_with(canvas, ",", 27, 26, 0.95f); return true;
        case ButtonSign::ZR: key_with(canvas, "Shift", 36, 27, 0.42f); return true;
        case ButtonSign::L: key_with(canvas, "Q", 27, 26, 0.48f); return true;
        case ButtonSign::ZL: key_with(canvas, "Alt", 34, 27, 0.44f); return true;
        case ButtonSign::RightStick: moving_mouse(canvas, m); return true;
        case ButtonSign::PressRightStick: key_with(canvas, "Ins", 29, 27, 0.44f); return true;
        case ButtonSign::LeftStick: four_keys(canvas, kWalk, 0, 11.2f, m); return true;
        case ButtonSign::PressLeftStick: key_with(canvas, "F", 27, 27, 0.48f); return true;
        case ButtonSign::Plus: key_with(canvas, "Esc", 28, 26, 0.42f); return true;
        case ButtonSign::Minus: key_with(canvas, "Tab", 28, 26, 0.42f); return true;
        case ButtonSign::TurnRightStick: mouse(canvas, MousePart::None, 16, 22, m + Point{0, 6}); turn_arrow(canvas); return true;
        case ButtonSign::TurnLeftStick: four_keys(canvas, kWalk, 0, 11, m + Point{0, 7}); turn_arrow(canvas); return true;
        case ButtonSign::LeftStickUpDown: four_keys(canvas, kWalk, kUp | kDown, 14, m); return true;
        case ButtonSign::LeftStickLeftRight: four_keys(canvas, kWalk, kLeft | kRight, 14, m); return true;
        case ButtonSign::LeftStickUp: key_with(canvas, "W", 28, 27, 0.48f); return true;
        case ButtonSign::LeftStickDown: key_with(canvas, "S", 28, 27, 0.48f); return true;
        default: return false;
    }
}

bool draw_keyboard_in_menu(Canvas& canvas, ButtonSign s) {
    const Point m = canvas.box().middle();
    switch (s) {
        case ButtonSign::A: mouse(canvas, MousePart::Left, 20, 29, m); return true;
        case ButtonSign::B: mouse(canvas, MousePart::Right, 20, 29, m); return true;
        case ButtonSign::X: key_with(canvas, "R", 27, 27, 0.48f); return true;
        default: return draw_keyboard(canvas, s);
    }
}

// The sticks of the game are right for all controllers. Its buttons go by their place, as in host_input.cpp: A is the right one.
bool draw_playstation(Canvas& canvas, ButtonSign s) {
    switch (s) {
        case ButtonSign::B: case ButtonSign::FightB: round_shape(canvas, Shape::Cross, 0x2F62C0); return true;
        case ButtonSign::A: case ButtonSign::FightA: round_shape(canvas, Shape::Circle, 0xC8303C); return true;
        case ButtonSign::X: case ButtonSign::FightX: round_shape(canvas, Shape::Triangle, 0x138A72); return true;
        case ButtonSign::Y: round_shape(canvas, Shape::Square, 0xB8449A); return true;
        case ButtonSign::R: bumper(canvas, "R1"); return true;
        case ButtonSign::ZR: trigger(canvas, "R2"); return true;
        case ButtonSign::L: bumper(canvas, "L1"); return true;
        case ButtonSign::ZL: trigger(canvas, "L2"); return true;
        case ButtonSign::Plus: menu_button(canvas, MenuButton::PillWithLines); return true;
        case ButtonSign::Minus: menu_button(canvas, MenuButton::PillWithRays); return true;
        default: return false;
    }
}

bool draw_xbox(Canvas& canvas, ButtonSign s) {
    switch (s) {
        case ButtonSign::B: case ButtonSign::FightB: round_letter(canvas, 'A', 0x2F8A35); return true;
        case ButtonSign::A: case ButtonSign::FightA: round_letter(canvas, 'B', 0xC22B2B); return true;
        case ButtonSign::X: case ButtonSign::FightX: round_letter(canvas, 'Y', 0xB87F00); return true;
        case ButtonSign::Y: round_letter(canvas, 'X', 0x2A62C4); return true;
        case ButtonSign::R: bumper(canvas, "RB"); return true;
        case ButtonSign::ZR: trigger(canvas, "RT"); return true;
        case ButtonSign::L: bumper(canvas, "LB"); return true;
        case ButtonSign::ZL: trigger(canvas, "LT"); return true;
        case ButtonSign::Plus: menu_button(canvas, MenuButton::Lines); return true;
        case ButtonSign::Minus: menu_button(canvas, MenuButton::Windows); return true;
        default: return false;
    }
}

bool draw(Canvas& canvas, ButtonSet set, ButtonSign s) {
    if (is_tilted_stick(s) && set != ButtonSet::Keyboard && set != ButtonSet::KeyboardInMenu) {
        tilted_stick(canvas, s == ButtonSign::LeftStickUp);
        return true;
    }
    switch (set) {
        case ButtonSet::Switch: return false;
        case ButtonSet::Keyboard: return draw_keyboard(canvas, s);
        case ButtonSet::KeyboardInMenu: return draw_keyboard_in_menu(canvas, s);
        case ButtonSet::PlayStation: case ButtonSet::Xbox:
            if (is_cross(s)) {
                cross(canvas, arms_of(s));
                return true;
            }
            return set == ButtonSet::Xbox ? draw_xbox(canvas, s) : draw_playstation(canvas, s);
    }
    return false;
}

}  // namespace

std::vector<u8> draw_button_icon(ButtonSet set, ButtonSign sign, u32 width, u32 height, u32 times) {
    constexpr float kTiltedStick = 38;  // It is drawn for this size, and its place is smaller
    Canvas canvas(width, height, times, is_tilted_stick(sign) ? kTiltedStick : static_cast<float>(width));
    return draw(canvas, set, sign) ? canvas.bytes() : std::vector<u8>{};
}

}  // namespace b2::gfx
