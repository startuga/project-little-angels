#include "tools/b2_launcher/shortcut.hpp"
#include "tools/b2_launcher/synth.hpp"

#include <process.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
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

void test_shortcut() {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / (L"b2_shortcut_test ação 日本 " + std::to_wstring(_getpid()));
    const fs::path desktop = dir / "desktop", program = dir / "one (1), ação" / "b2_launcher.exe", other = dir / "two" / "b2_launcher.exe";
    fs::remove_all(dir);
    for (const fs::path& p : {desktop, program.parent_path(), other.parent_path()}) fs::create_directories(p);
    for (const fs::path& p : {program, other}) std::ofstream(p) << "x";

    CHECK(find_shortcut(desktop, program).empty());
    CHECK(find_shortcut(dir / "nothing", program).empty());
    CHECK(create_shortcut(dir / "nothing", program, L"Project Little Angels").empty());
    std::ofstream(desktop / "broken.lnk") << "not a shortcut";
    std::ofstream(desktop / "Project Little Angels.txt") << "x";

    // One of the same name that opens something else stays as it is, and is not taken for ours
    const fs::path first = create_shortcut(desktop, other, L"Project Little Angels");
    CHECK(first == desktop / "Project Little Angels.lnk" && fs::exists(first));
    CHECK(find_shortcut(desktop, program).empty());
    const fs::path second = create_shortcut(desktop, program, L"Project Little Angels");
    CHECK(second == desktop / "Project Little Angels (2).lnk");
    CHECK(find_shortcut(desktop, program) == second && find_shortcut(desktop, other) == first);

    // It is found by what it opens, also with another name
    fs::rename(second, desktop / "jogo.LNK");
    CHECK(find_shortcut(desktop, program) == desktop / "jogo.LNK");
    fs::remove(desktop / "jogo.LNK");
    CHECK(find_shortcut(desktop, program).empty());
    fs::remove_all(dir);

    CHECK(fs::is_directory(desktop_folder()));
}

}  // namespace

int main() {
    test_effects();
    test_background();
    test_shortcut();
    if (g_failures == 0) std::printf("[b2_launcher_tests] ALL PASSED!\n");
    return g_failures == 0 ? 0 : 1;
}
