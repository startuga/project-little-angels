#pragma once

#include "common/types.hpp"

#include <array>
#include <random>
#include <vector>

namespace b2::launcher {

enum class Effect { Move, Enter, Back, Count };

// Calculates the sounds of the launcher. They follow the style of the main menu of the game (a double tap of air to move,
// a deep muffled strike to enter, a breath to go back, and slow quiet chords behind), but no sound comes from the game.
class Synth {
public:
    static constexpr u32 kRate = 48000;
    // The speakers of 5.1 sound, as in the game, so that on every PC both are as loud: front, centre, low, back
    static constexpr usize kChannels = 6;

    Synth();

    void play(Effect effect);
    // Loudness from 0 to 1. The background takes a moment to follow.
    void set_background(float level) { background_wanted_ = level; }
    void set_effects(float level) { effects_wanted_ = level; }
    // Writes `frames` times one value for each channel
    void render(float* out, usize frames);

private:
    // A sine that turns by itself: much cheaper than calculating each one
    struct Tone {
        double re = 0, im = 0, step_re = 1, step_im = 0;
        void start(double hertz, double turn);
        float next();
    };
    struct Voice {
        std::array<Tone, 4> left, right;
        float level = 0;
        // In samples
        u32 wait = 0, attack = 0, release = 0;
        u32 at = 0, end = 0;  // The same when it is free
    };
    struct Playing {
        usize effect = 0, at = 0;
    };

    void next_chord();

    std::minstd_rand random_;
    std::array<std::vector<float>, static_cast<usize>(Effect::Count)> effects_;
    std::vector<Playing> playing_;
    std::array<Voice, 14> voices_;
    usize chord_ = 0;
    u32 until_chord_ = 0;
    float background_ = 0, background_wanted_ = 0;
    float effects_level_ = 0, effects_wanted_ = 0;
};

}  // namespace b2::launcher
