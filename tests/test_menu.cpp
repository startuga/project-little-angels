#include "menu/game_menu.hpp"

#include <SDL3/SDL.h>
#include <process.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

using namespace b2;
using namespace b2::menu;

namespace {

int g_failures = 0;
#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            std::fprintf(stderr, "FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++g_failures; \
        } \
    } while (0)

bool press(GameMenu& menu, SDL_Scancode key) {
    SDL_Event e{};
    e.type = SDL_EVENT_KEY_DOWN;
    e.key.scancode = key;
    e.key.down = true;
    return menu.take(e, nullptr);
}

std::string read(const std::filesystem::path& path) {
    std::stringstream text;
    text << std::ifstream(path).rdbuf();
    return text.str();
}

void test_keys(const std::filesystem::path& folder) {
    platform::SettingsFile file(folder / "keys.ini");
    CHECK(file.save());
    GameMenu menu(file, {});
    CHECK(!menu.is_open() && !press(menu, SDL_SCANCODE_RIGHT));  // The game takes it
    CHECK(press(menu, SDL_SCANCODE_F5) && menu.is_open());
    CHECK(menu.changed_at() == 0);

    // It opens at Graphics, and Internal Resolution is the first there
    CHECK(press(menu, SDL_SCANCODE_RIGHT));
    CHECK(menu.wanted().internal_height > 720 && menu.changed_at() > 0);
    CHECK(read(file.path()).find("internal_resolution = original") != std::string::npos);  // Not yet
    CHECK(press(menu, SDL_SCANCODE_ESCAPE) && !menu.is_open());
    CHECK(platform::SettingsFile(file.path()).values() == menu.wanted());
    CHECK(!press(menu, SDL_SCANCODE_ESCAPE));  // Now it is a pause of the game

    CHECK(press(menu, SDL_SCANCODE_F5) && press(menu, SDL_SCANCODE_LEFT) && press(menu, SDL_SCANCODE_F5) && !menu.is_open());
    CHECK(platform::SettingsFile(file.path()).values() == platform::Settings{});

    // Through all the tabs, and back to the first
    press(menu, SDL_SCANCODE_F5);
    for (int i = 0; i < kTabs; ++i) press(menu, SDL_SCANCODE_E);
    press(menu, SDL_SCANCODE_RIGHT);
    CHECK(menu.wanted().internal_height > 720);
    CHECK(menu.save() && platform::SettingsFile(file.path()).values() == menu.wanted());  // The game can close with it open
}

// Only the language and the sound output wait for the next start
void test_notice(const std::filesystem::path& folder) {
    platform::SettingsFile file(folder / "notice.ini");
    GameMenu menu(file, {});
    press(menu, SDL_SCANCODE_F5);  // At Graphics
    for (int tab = 0; tab < kTabs; ++tab) {
        int later = 0;
        for (int row = 0; row < 20; ++row) {  // More than any of them has
            later += !menu.notice().empty();
            press(menu, SDL_SCANCODE_DOWN);
        }
        const bool has_one = tab == 3 || tab == 4;  // Interface and Sound
        CHECK((later > 0) == has_one);
        press(menu, SDL_SCANCODE_E);
    }
}

// The options of an upscaler are only there with it, right after it
void test_upscaler_rows(const std::filesystem::path& folder) {
    const auto after_upscaler = [](platform::Upscaler which) {
        platform::Settings s;
        s.upscaler = which;
        std::string found;
        bool after = false;
        for (const platform::Option& o : options_of(platform::Category::Graphics, s)) {
            if (after && (o.key.starts_with("upscaler_") || o.key.starts_with("dlss_"))) found += std::string(o.key) + " ";
            else if (after) break;
            after |= o.key == "upscaler";
        }
        return found;
    };
    CHECK(after_upscaler(platform::Upscaler::Off).empty());
    CHECK(after_upscaler(platform::Upscaler::Dlss) == "upscaler_quality dlss_model ");
    for (const auto other : {platform::Upscaler::Fsr, platform::Upscaler::Xess}) CHECK(after_upscaler(other) == "upscaler_quality ");

    // Without the file of DLSS each one of its rows says so
    platform::SettingsFile file(folder / "upscaler.ini");
    file.set("video", "upscaler", "dlss");
    GameMenu menu(file, {.upscaler_folder = folder / "upscalers"});
    press(menu, SDL_SCANCODE_F5);
    int without_file = 0;
    const auto rows = options_of(platform::Category::Graphics, file.values()).size();
    for (usize row = 0; row < rows; ++row) {
        without_file += !menu.notice().empty();
        press(menu, SDL_SCANCODE_DOWN);
    }
    CHECK(without_file == 3);
}

void test_not_saved(const std::filesystem::path& folder) {
    platform::SettingsFile file(folder / "no folder" / "x.ini");
    GameMenu menu(file, {});
    press(menu, SDL_SCANCODE_F5);
    press(menu, SDL_SCANCODE_RIGHT);
    press(menu, SDL_SCANCODE_ESCAPE);
    CHECK(menu.is_open());  // It says that the file could not be written
    press(menu, SDL_SCANCODE_ESCAPE);
    CHECK(!menu.is_open());
}

void test_picture(const std::filesystem::path& folder) {
    platform::SettingsFile file(folder / "picture.ini");
    GameMenu menu(file, {});
    press(menu, SDL_SCANCODE_F5);
    for (const auto& [width, height] : {std::pair{1280u, 720u}, {3840u, 2160u}, {2560u, 1080u}, {1000u, 800u}, {320u, 180u}}) {
        const GameMenu::Picture& p = menu.picture(width, height);
        CHECK(p.size.width > 0 && p.size.height > 0 && p.x + p.size.width <= width && p.y + p.size.height <= height);
        CHECK(p.pixels.size() == usize{p.size.width} * p.size.height * 4);
        bool solid = false, multiplied = true;
        for (usize i = 0; i < p.pixels.size(); i += 4) {
            solid |= p.pixels[i + 3] > 200;
            multiplied &= std::max({p.pixels[i], p.pixels[i + 1], p.pixels[i + 2]}) <= p.pixels[i + 3];
        }
        CHECK(solid && multiplied);
        const u32 serial = p.serial;
        CHECK(menu.picture(width, height).serial == serial);  // Nothing changed
        press(menu, SDL_SCANCODE_DOWN);
        CHECK(menu.picture(width, height).serial != serial);
    }
}

}  // namespace

int main() {
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) return 1;
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / ("b2_menu_tests_" + std::to_string(_getpid()));
    std::filesystem::create_directories(folder);
    test_keys(folder);
    test_notice(folder);
    test_upscaler_rows(folder);
    test_not_saved(folder);
    test_picture(folder);
    std::filesystem::remove_all(folder);
    SDL_Quit();
    if (g_failures == 0) std::printf("ALL PASSED\n");
    return g_failures == 0 ? 0 : 1;
}
