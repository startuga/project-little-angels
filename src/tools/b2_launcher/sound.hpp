#pragma once

#include "synth.hpp"

struct SDL_AudioStream;

namespace b2::launcher {

// Plays the sounds of the launcher on the output that Windows uses. Without one it is silent.
class Sound {
public:
    Sound();
    ~Sound();  // Lets the last sound end first
    Sound(const Sound&) = delete;
    Sound& operator=(const Sound&) = delete;

    void play(Effect effect);
    void set_levels(float background, float effects);  // From 0 to 1

private:
    Synth synth_;  // Also used by the thread of the output, which holds the lock of the stream meanwhile
    SDL_AudioStream* stream_ = nullptr;
};

}  // namespace b2::launcher
