#include "synth.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <numbers>

namespace b2::launcher {

namespace {

constexpr double kTurn = 2 * std::numbers::pi;
constexpr float kSeconds = static_cast<float>(Synth::kRate);

float decibels(float v) { return std::pow(10.0f, v / 20); }

// Lets a band of frequencies through. Its middle can move while it runs.
class Band {
public:
    float next(float in, float hertz, float narrowness) {
        const float g = std::tan(static_cast<float>(std::numbers::pi) * hertz / kSeconds), k = 1 / narrowness;
        const float a = 1 / (1 + g * (g + k));
        const float band = a * (first_ + g * (in - second_)), low = second_ + g * band;
        first_ = 2 * band - first_;
        second_ = 2 * low - second_;
        return k * band;
    }

private:
    float first_ = 0, second_ = 0;
};

// Takes the high frequencies away, as something soft in between does
class Curtain {
public:
    explicit Curtain(float hertz) : part_(1 - std::exp(-2 * static_cast<float>(std::numbers::pi) * hertz / kSeconds)) {}
    float next(float in) {
        for (float& layer : layers_) in = layer += part_ * (in - layer);
        return in;
    }

private:
    float part_;
    std::array<float, 3> layers_{};
};

// A line through points of time (in seconds) and loudness (in decibels)
struct Point {
    float at, loudness;
};
float follow(const std::vector<Point>& line, float at) {
    if (at <= line.front().at) return line.front().loudness;
    for (usize i = 1; i < line.size(); ++i) {
        const Point &a = line[i - 1], &b = line[i];
        if (at < b.at) return a.loudness + (b.loudness - a.loudness) * (at - a.at) / (b.at - a.at);
    }
    return line.back().loudness;
}

// Shapes what `sound` calculates for each moment. The sound itself has a steady loudness of about 1.
template <typename Fn>
std::vector<float> shaped(const std::vector<Point>& line, Fn sound) {
    std::vector<float> out(static_cast<usize>(line.back().at * kSeconds));
    for (usize i = 0; i < out.size(); ++i) {
        const float at = static_cast<float>(i) / kSeconds;
        out[i] = sound(at) * decibels(follow(line, at));
    }
    return out;
}

class Noise {
public:
    explicit Noise(u32 seed) : random_(seed) {}
    float next() { return spread_(random_); }

private:
    std::minstd_rand random_;
    std::normal_distribution<float> spread_{0, 1};
};

// Two quick taps, as of something light in the air
std::vector<float> move_sound() {
    Noise noise(11);
    Band body, edge, low;
    Curtain curtain(5500);
    return shaped({{0, -60}, {0.006f, -36}, {0.012f, -34}, {0.034f, -48}, {0.050f, -52}, {0.066f, -50}, {0.078f, -38}, {0.088f, -34}, {0.112f, -49},
                   {0.135f, -55}, {0.180f, -64}, {0.225f, -69}, {0.240f, -90}},
                  [&](float at) {
                      const float n = noise.next();
                      const float middle = at < 0.055f ? 1700 + 9000 * at : 2300 - 3000 * (at - 0.055f);
                      return 1.35f * curtain.next(2.7f * body.next(n, middle, 1.5f) + 0.9f * edge.next(n, 3200, 1.8f) + 2.0f * low.next(n, 850, 1.2f));
                  });
}

// A breath that comes near and stops
std::vector<float> back_sound() {
    Noise noise(23);
    Band body, chest, air;
    return shaped({{0, -72}, {0.020f, -58}, {0.060f, -44}, {0.100f, -36}, {0.128f, -36}, {0.142f, -48}, {0.170f, -53}, {0.260f, -55}, {0.310f, -57},
                   {0.345f, -66}, {0.380f, -90}},
                  [&](float at) {
                      const float n = noise.next();
                      const float middle = at < 0.12f ? 720 + 3200 * at : 760;
                      return 5.0f * body.next(n, middle, 2.6f) + 1.6f * chest.next(n, 600, 3.0f) + 0.22f * air.next(n, 6000, 0.4f);
                  });
}

// A deep strike behind a curtain, which goes on sounding for a second
std::vector<float> enter_sound() {
    Noise noise(37);
    Band thump;
    Curtain curtain(1100);
    struct Part {
        float hertz, level, fade;  // Seconds until it is 60 dB weaker
    };
    // Notes that go with all the chords below
    constexpr Part kParts[] = {{130.8f, 0.30f, 0.7f}, {174.6f, 0.55f, 1.0f}, {207.7f, 0.62f, 1.0f}, {261.6f, 1.0f, 1.25f}, {258.0f, 0.55f, 0.9f},
                               {311.1f, 0.14f, 0.7f}, {466.2f, 0.60f, 0.9f}, {523.3f, 0.14f, 0.6f}, {932.3f, 0.80f, 0.7f}};
    std::vector<Band> bands(std::size(kParts));
    return shaped({{0, -58}, {0.010f, -42}, {0.030f, -32}, {0.060f, -28}, {0.150f, -27}, {0.260f, -26}, {0.400f, -28}, {0.460f, -31}, {0.560f, -39},
                   {0.800f, -39}, {1.000f, -43}, {1.120f, -53}, {1.180f, -90}},
                  [&](float at) {
                      const float n = noise.next();
                      float sum = 1.6f * std::exp(-at * 9) * thump.next(n, 170, 1.1f) * 9;
                      for (usize i = 0; i < bands.size(); ++i) {
                          const Part& p = kParts[i];
                          const float phase = static_cast<float>(kTurn) * p.hertz * at + static_cast<float>(i * i);
                          // Partly a tone and partly noise around it, so that it is not as clean as a bell
                          sum += p.level * decibels(-60 * at / p.fade * 0.35f) * (std::sin(phase) + 6 * std::sqrt(400 / p.hertz) * bands[i].next(n, p.hertz, 24));
                      }
                      return 0.75f * curtain.next(sum);
                  });
}

constexpr float kBackgroundLevel = 0.0072f;  // Of each note
constexpr usize kNotes = 5;
// In half steps from the A of 440 Hz. Open chords with a second in them, which float without going anywhere.
constexpr int kChords[][kNotes] = {{-16, -9, -2, -1, 6}, {-20, -13, -4, -2, 3}, {-23, -11, -4, 1, 3}, {-18, -11, -6, -2, 1},
                                   {-13, -6, -1, 6, 8}, {-16, -4, -1, 1, 10}};

}  // namespace

void Synth::Tone::start(double hertz, double turn) {
    re = std::cos(turn);
    im = std::sin(turn);
    step_re = std::cos(kTurn * hertz / kRate);
    step_im = std::sin(kTurn * hertz / kRate);
}

float Synth::Tone::next() {
    const double r = re * step_re - im * step_im;
    im = re * step_im + im * step_re;
    re = r;
    return static_cast<float>(im);
}

Synth::Synth() : random_(std::random_device{}()), effects_{move_sound(), enter_sound(), back_sound()} {}

void Synth::play(Effect effect) {
    constexpr usize kMost = 6;  // Together, when a direction is held
    if (playing_.size() < kMost) playing_.push_back({static_cast<usize>(effect), 0});
}

// The notes of a chord come one after the other and go the same way, so each chord swells and almost disappears
void Synth::next_chord() {
    std::uniform_real_distribution<float> part(0, 1);
    chord_ = (chord_ + 1 + random_() % (std::size(kChords) - 1)) % std::size(kChords);
    for (const int note : kChords[chord_]) {
        const auto voice = std::ranges::find_if(voices_, [](const Voice& v) { return v.at == v.end; });
        if (voice == voices_.end()) break;
        Voice& v = *voice;
        const double hertz = 440 * std::exp2(note / 12.0);
        // Slightly different on each side, so that it is wide and moves by itself
        for (auto* side : {&v.left, &v.right}) {
            for (usize i = 0; i < side->size(); ++i) {
                const double away = (part(random_) - 0.5) * 1.6;  // Hertz
                const double times = i < 2 ? 1 : static_cast<double>(i);
                (*side)[i].start(times * (hertz + away), kTurn * part(random_));
            }
        }
        v.level = kBackgroundLevel * (0.55f + 0.45f * part(random_)) * static_cast<float>(std::min(1.0, std::sqrt(400 / hertz)));
        v.attack = static_cast<u32>((3.5f + 2.5f * part(random_)) * kSeconds);
        v.release = static_cast<u32>((4.5f + 2.5f * part(random_)) * kSeconds);
        v.wait = static_cast<u32>(3.5f * part(random_) * kSeconds);
        v.at = 0;
        v.end = v.attack + static_cast<u32>(1.5f * part(random_) * kSeconds) + v.release;
    }
    until_chord_ = static_cast<u32>((9.5f + 2.0f * part(random_)) * kSeconds);
}

void Synth::render(float* out, usize frames) {
    for (usize i = 0; i < frames; ++i, out += kChannels) {
        float left = 0, right = 0;
        if (background_ > 0 || background_wanted_ > 0) {  // Otherwise the chords wait
            const float step = 1 / (background_wanted_ > background_ ? 2.5f : 0.4f) / kSeconds;
            background_ += std::clamp(background_wanted_ - background_, -step, step);
            if (until_chord_ == 0) next_chord();
            --until_chord_;
            for (Voice& v : voices_) {
                if (v.at == v.end) continue;
                if (v.wait > 0) {
                    --v.wait;
                    continue;
                }
                const float open = v.at < v.attack ? static_cast<float>(v.at) / static_cast<float>(v.attack)
                                                   : std::min(static_cast<float>(v.end - v.at) / static_cast<float>(v.release), 1.0f);
                const float level = v.level * open * open * (3 - 2 * open) * background_;
                constexpr float kParts[] = {0.75f, 0.75f, 0.16f, 0.05f};
                for (usize t = 0; t < v.left.size(); ++t) {
                    left += level * kParts[t] * v.left[t].next();
                    right += level * kParts[t] * v.right[t].next();
                }
                ++v.at;
            }
        }
        effects_level_ += std::clamp(effects_wanted_ - effects_level_, -0.002f, 0.002f);
        float middle = 0;
        for (Playing& p : playing_) middle += effects_[p.effect][p.at++];
        middle *= effects_level_;
        std::erase_if(playing_, [&](const Playing& p) { return p.at == effects_[p.effect].size(); });
        constexpr float kBack = 0.66f;
        out[0] = left + middle;
        out[1] = right + middle;
        out[2] = out[3] = 0;
        out[4] = left * kBack;
        out[5] = right * kBack;
    }
}

}  // namespace b2::launcher
