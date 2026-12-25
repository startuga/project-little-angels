#include "sound.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <array>

namespace b2::launcher {

Sound::Sound() {
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) return;
    const SDL_AudioSpec format{SDL_AUDIO_F32, static_cast<int>(Synth::kChannels), static_cast<int>(Synth::kRate)};
    const SDL_AudioStreamCallback more = [](void* synth, SDL_AudioStream* stream, int bytes, int) {
        std::array<float, 256 * Synth::kChannels> samples;
        while (bytes > 0) {
            static_cast<Synth*>(synth)->render(samples.data(), samples.size() / Synth::kChannels);
            SDL_PutAudioStreamData(stream, samples.data(), sizeof(samples));
            bytes -= static_cast<int>(sizeof(samples));
        }
    };
    stream_ = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &format, more, &synth_);
    if (stream_) SDL_ResumeAudioStreamDevice(stream_);
}

Sound::~Sound() {
    if (stream_) {
        SDL_LockAudioStream(stream_);
        synth_.set_background(0);
        SDL_UnlockAudioStream(stream_);
        SDL_Delay(400);
        SDL_DestroyAudioStream(stream_);
    }
}

void Sound::play(Effect effect) {
    if (!stream_) return;
    SDL_LockAudioStream(stream_);
    synth_.play(effect);
    SDL_UnlockAudioStream(stream_);
}

void Sound::set_levels(float background, float effects) {
    if (!stream_) return;
    SDL_LockAudioStream(stream_);
    synth_.set_background(background);
    synth_.set_effects(effects);
    SDL_UnlockAudioStream(stream_);
}

}  // namespace b2::launcher
