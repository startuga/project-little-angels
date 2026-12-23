#pragma once

#include "common/types.hpp"

#include <cstddef>

namespace b2::platform {

struct AudioConfig {
    bool muted = false;      // true in --headless or --mute (keeps exact timing without speaker output)
    float master_volume = 1.0f;
};

AudioConfig& audio_config();

// Host SDL3 48 kHz S16LE AudioOut backend for nn::audio
class HostAudioOut {
public:
    HostAudioOut() = default;
    ~HostAudioOut();

    HostAudioOut(const HostAudioOut&) = delete;
    HostAudioOut& operator=(const HostAudioOut&) = delete;

    bool open(u32 sample_rate, u32 channels);
    void close();
    void set_started(bool started);
    void set_volume(float vol);

    // Push interleaved S16LE PCM bytes to SDL3 audio stream (or discard silently if muted).
    void submit_pcm_s16(const void* data, std::size_t bytes);

    // Bytes currently queued inside SDL3 audio stream (0 if muted/unopened).
    int queued_bytes() const;

    // False when muted or without a sound device: nothing takes the sound, so the caller has to keep the time.
    bool has_output() const;

    u32 sample_rate() const { return sample_rate_; }
    u32 channels() const { return channels_; }
    bool is_open() const { return open_; }

private:
    void* stream_ = nullptr;  // SDL_AudioStream*
    u32 sample_rate_ = 48000;
    u32 channels_ = 2;
    float volume_ = 1.0f;
    bool open_ = false;
    bool sdl_audio_inited_ = false;
};

}  // namespace b2::platform
