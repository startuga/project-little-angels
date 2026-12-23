#include "platform/host_audio.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cstdio>

namespace b2::platform {

AudioConfig& audio_config() {
    static AudioConfig cfg{};
    return cfg;
}

HostAudioOut::~HostAudioOut() { close(); }

bool HostAudioOut::open(u32 sample_rate, u32 channels) {
    close();
    sample_rate_ = sample_rate ? sample_rate : 48000u;
    channels_ = (channels >= 1u && channels <= 6u) ? channels : 2u;

    if (audio_config().muted) {
        open_ = true;
        std::fprintf(stderr, "[b2_audio] AudioOut opened in muted/headless timing mode (%u Hz, %u ch S16LE)\n",
                     sample_rate_, channels_);
        std::fflush(stderr);
        return true;
    }

    // SDL counts these calls, so each output takes its own and close() gives it back
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        std::fprintf(stderr, "[b2_audio] WARNING: SDL_InitSubSystem(AUDIO) failed: %s (running muted)\n",
                     SDL_GetError());
        std::fflush(stderr);
        open_ = true;
        return true;
    }
    sdl_audio_inited_ = true;

    SDL_AudioSpec spec{};
    spec.format = SDL_AUDIO_S16;
    spec.channels = static_cast<int>(channels_);
    spec.freq = static_cast<int>(sample_rate_);

    SDL_AudioStream* st = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
    if (!st) {
        std::fprintf(stderr, "[b2_audio] WARNING: SDL_OpenAudioDeviceStream failed: %s (running muted)\n",
                     SDL_GetError());
        std::fflush(stderr);
        open_ = true;
        return true;
    }

    SDL_SetAudioStreamGain(st, std::clamp(volume_ * audio_config().master_volume, 0.0f, 1.0f));
    stream_ = st;
    open_ = true;
    SDL_AudioSpec src_s{}, dst_s{};
    SDL_GetAudioStreamFormat(st, &src_s, &dst_s);
    std::fprintf(stderr, "[b2_audio] SDL3 AudioOut ready (%u Hz, %u ch S16LE -> %d Hz, %d ch)\n",
                 sample_rate_, channels_, dst_s.freq, dst_s.channels);
    std::fflush(stderr);
    return true;
}

void HostAudioOut::close() {
    if (stream_) {
        SDL_DestroyAudioStream(static_cast<SDL_AudioStream*>(stream_));
        stream_ = nullptr;
    }
    if (sdl_audio_inited_) {
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        sdl_audio_inited_ = false;
    }
    open_ = false;
}

void HostAudioOut::set_started(bool started) {
    if (!stream_) return;
    auto* st = static_cast<SDL_AudioStream*>(stream_);
    if (started) SDL_ResumeAudioStreamDevice(st);
    else SDL_PauseAudioStreamDevice(st);
}

void HostAudioOut::set_volume(float vol) {
    volume_ = std::clamp(vol, 0.0f, 1.0f);
    if (stream_) {
        SDL_SetAudioStreamGain(static_cast<SDL_AudioStream*>(stream_),
                               std::clamp(volume_ * audio_config().master_volume, 0.0f, 1.0f));
    }
}

void HostAudioOut::submit_pcm_s16(const void* data, std::size_t bytes) {
    if (!stream_ || !data || bytes == 0 || audio_config().muted) return;
    SDL_PutAudioStreamData(static_cast<SDL_AudioStream*>(stream_), data, static_cast<int>(bytes));
}

int HostAudioOut::queued_bytes() const {
    if (!stream_) return 0;
    return SDL_GetAudioStreamQueued(static_cast<SDL_AudioStream*>(stream_));
}

bool HostAudioOut::has_output() const { return stream_ != nullptr && !audio_config().muted; }

}  // namespace b2::platform
