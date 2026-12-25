#include "tools/b2_launcher/synth.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

using namespace b2;
using namespace b2::launcher;

namespace {

int g_failures = 0;
#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            std::fprintf(stderr, "FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++g_failures; \
        } \
    } while (0)

std::vector<float> listen(Synth& synth, float seconds) {
    std::vector<float> out(static_cast<usize>(seconds * static_cast<float>(Synth::kRate)) * Synth::kChannels);
    // In pieces of other sizes than those of the program
    for (usize at = 0; at < out.size();) {
        const usize frames = std::min<usize>((out.size() - at) / Synth::kChannels, 331);
        synth.render(out.data() + at, frames);
        at += frames * Synth::kChannels;
    }
    return out;
}

float peak(const std::vector<float>& samples) {
    float most = 0;
    for (const float s : samples) most = std::isfinite(s) ? std::max(most, std::abs(s)) : 1000;
    return most;
}

// The largest step from one sample to the next of the same speaker: a click is a large one
float roughest(const std::vector<float>& samples) {
    float most = 0;
    for (usize i = Synth::kChannels; i < samples.size(); ++i) most = std::max(most, std::abs(samples[i] - samples[i - Synth::kChannels]));
    return most;
}

void test_effects() {
    for (const Effect effect : {Effect::Move, Effect::Enter, Effect::Back}) {
        Synth synth;
        CHECK(peak(listen(synth, 0.1f)) == 0);  // Silent until it is told otherwise
        synth.play(effect);
        CHECK(peak(listen(synth, 1.5f)) == 0);
        synth.set_effects(1);
        CHECK(peak(listen(synth, 0.1f)) == 0);
        synth.play(effect);
        const std::vector<float> sound = listen(synth, 1.5f);
        CHECK(peak(sound) > 0.02f && peak(sound) < 0.3f);
        CHECK(std::abs(sound[0]) < 0.002f);
        CHECK(peak(listen(synth, 0.1f)) == 0);  // It ends

        // A direction that is held: many at once, and never too loud
        for (int i = 0; i < 100; ++i) synth.play(effect);
        CHECK(peak(listen(synth, 1.5f)) < 1);
        CHECK(peak(listen(synth, 0.1f)) == 0);
    }
}

void test_background() {
    Synth synth;
    synth.set_background(1);
    const std::vector<float> minutes = listen(synth, 240);
    CHECK(peak(minutes) > 0.01f && peak(minutes) < 0.1f);
    CHECK(roughest(minutes) < 0.01f);  // Nothing starts or ends at once
    // It never stops for long
    const usize piece = usize{20} * Synth::kRate * Synth::kChannels;
    for (usize at = 0; at + piece <= minutes.size(); at += piece) {
        CHECK(peak({minutes.begin() + static_cast<std::ptrdiff_t>(at), minutes.begin() + static_cast<std::ptrdiff_t>(at + piece)}) > 0.005f);
    }
    synth.set_background(0);
    CHECK(roughest(listen(synth, 1)) < 0.01f);
    CHECK(peak(listen(synth, 1)) == 0);
    synth.set_background(1);
    CHECK(roughest(listen(synth, 10)) < 0.01f);
}

}  // namespace

int main() {
    test_effects();
    test_background();
    if (g_failures == 0) std::printf("[b2_launcher_tests] ALL PASSED!\n");
    return g_failures == 0 ? 0 : 1;
}
