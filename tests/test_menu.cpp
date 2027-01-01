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

// As the game has them: in the order of its phases, not of the story
std::vector<rt::Place> some_places() {
    return {{0x115, 1, "TUTO_SELECT"},   {0x120, 2, "INTRO_EV"},      {0x120, 3, "BATTLE_A"},     {0x212, 4, "P212_EVENT"}, {0x212, 5, "P212_PLAZA"},
            {0x216, 6, "P216_BTL01_END"}, {0x216, 7, "P216_MOVE_2"}, {0x228, 8, "P228_SAVE"},    {0x280, 9, "P280_START_NEW"}, {0x5a0, 10, "P5A0_BTL_B"}};
}

void test_chapters() {
    const auto chapters = chapters_of(some_places());
    CHECK(chapters.size() == 4);  // None without points
    CHECK(chapters[0].name == "Prologue" && chapters[0].points.size() == 3);
    CHECK(chapters[0].points[0].place.text == "INTRO_EV" && chapters[0].points[0].name == "Start of the chapter");  // Before the practice
    CHECK(chapters[0].points[1].area == 1 && chapters[0].points[2].area == 2);
    CHECK(chapters[1].name == "Chapter I" && chapters[1].points.size() == 5 && chapters[1].points[4].area == 3);
    CHECK(chapters[2].name == "Chapter VI" && chapters[2].points[0].area == 0);
    CHECK(chapters[3].name == "Chapter XII" && chapters[3].points[0].place.name == 10);
    CHECK(chapters_of({}).empty());

    const std::pair<const char*, const char*> names[] = {
        {"P216_BTL01_END", "After battle 1"}, {"P216_MOVE_2", "Path 2"},       {"P228_SAVE", "Checkpoint"},           {"P5A0_BTL_B", "Battle B"},
        {"P212_GATE_EV_END", "After the gate scene"}, {"P266_WATER_EVENT", "Water, scene"}, {"P229_01", "Part 1"}, {"LAVA_START", "Lava"}, {"P370_START", "Start of the area"}};
    for (const auto& [from, to] : names) CHECK(name_of_point(from) == to);
}

// What the game does, without one
struct FakeGame {
    std::optional<rt::Place> at = rt::Place{0x212, 0, "P212_PLAZA"};
    int copies = 0;
    bool can_copy = true;
    Story story() {
        return {some_places, [this] { return at; }, [this] { return ++copies, can_copy; }};
    }
};

void test_cheats(const std::filesystem::path& folder) {
    platform::SettingsFile file(folder / "cheats.ini");
    CHECK(file.save());
    const std::string before = read(file.path());
    FakeGame game;
    GameMenu menu(file, {}, game.story());
    CHECK(press(menu, SDL_SCANCODE_F6) && menu.is_open() && menu.cheats() == rt::Cheats{});

    press(menu, SDL_SCANCODE_RIGHT);
    CHECK(menu.cheats().invincible && game.copies == 1 && !menu.notice().empty());  // It says that there is a copy
    press(menu, SDL_SCANCODE_DOWN);
    CHECK(menu.notice().empty());
    press(menu, SDL_SCANCODE_RETURN);
    press(menu, SDL_SCANCODE_DOWN);
    press(menu, SDL_SCANCODE_LEFT);
    press(menu, SDL_SCANCODE_DOWN);
    press(menu, SDL_SCANCODE_RIGHT);
    CHECK((menu.cheats() == rt::Cheats{true, true, true, true, 1}));
    press(menu, SDL_SCANCODE_DOWN);
    for (const u32 halos : {2u, 3u, 4u, 1u, 2u}) {
        press(menu, SDL_SCANCODE_RIGHT);
        CHECK(menu.cheats().halos == halos);
    }
    for (const u32 halos : {1u, 4u, 3u}) {
        press(menu, SDL_SCANCODE_LEFT);
        CHECK(menu.cheats().halos == halos);
    }
    CHECK(game.copies == 1);

    // Each key has its menu, and goes from the other to it
    CHECK(press(menu, SDL_SCANCODE_F5) && menu.is_open());
    press(menu, SDL_SCANCODE_RIGHT);
    CHECK(menu.wanted().internal_height > 720);
    CHECK(press(menu, SDL_SCANCODE_LEFT) && press(menu, SDL_SCANCODE_F6) && menu.is_open());
    CHECK(press(menu, SDL_SCANCODE_F6) && !menu.is_open());
    CHECK(menu.cheats().invincible && menu.cheats().halos == 3 && menu.changed_at() > 0);
    CHECK(read(file.path()) == before);  // They are not in the settings
}

void test_go_to(const std::filesystem::path& folder) {
    platform::SettingsFile file(folder / "places.ini");
    FakeGame game;
    GameMenu menu(file, {}, game.story());
    press(menu, SDL_SCANCODE_F6);
    press(menu, SDL_SCANCODE_E);

    // It is at the plaza of Chapter I. One OK is not enough, and neither are two on different points.
    press(menu, SDL_SCANCODE_RETURN);
    CHECK(menu.is_open() && !menu.notice().empty() && game.copies == 0);
    press(menu, SDL_SCANCODE_UP);
    CHECK(menu.notice().empty());
    press(menu, SDL_SCANCODE_RETURN);
    CHECK(menu.is_open() && !menu.take_place());
    press(menu, SDL_SCANCODE_DOWN);
    press(menu, SDL_SCANCODE_RETURN);
    press(menu, SDL_SCANCODE_RETURN);
    CHECK(!menu.is_open() && game.copies == 1);
    const auto place = menu.take_place();
    CHECK(place && place->phase == 0x212 && place->name == 5);
    CHECK(!menu.take_place());  // Only once

    // To the chapter before, without a copy of the save
    FakeGame full{.can_copy = false};
    GameMenu other(file, {}, full.story());
    press(other, SDL_SCANCODE_F6);
    press(other, SDL_SCANCODE_E);
    press(other, SDL_SCANCODE_LEFT);
    press(other, SDL_SCANCODE_RETURN);
    press(other, SDL_SCANCODE_RETURN);
    CHECK(other.is_open() && !other.take_place() && !other.notice().empty());
    press(other, SDL_SCANCODE_RETURN);
    CHECK(!other.is_open() && full.copies == 1);
    const auto start = other.take_place();
    CHECK(start && start->text == "INTRO_EV");

    // In the main menu there is nowhere to leave from, and before the game has read its places there are none
    FakeGame title{.at = std::nullopt};
    GameMenu early(file, {}, title.story()), empty(file, {});
    for (GameMenu* m : {&early, &empty}) {
        press(*m, SDL_SCANCODE_F6);
        press(*m, SDL_SCANCODE_E);
        for (const SDL_Scancode key : {SDL_SCANCODE_RIGHT, SDL_SCANCODE_LEFT, SDL_SCANCODE_DOWN, SDL_SCANCODE_RETURN, SDL_SCANCODE_RETURN}) press(*m, key);
        CHECK(m->is_open() && !m->take_place() && !m->notice().empty());
        CHECK(m->picture(1280, 720).pixels.size() > 0);
    }
}

void test_picture(const std::filesystem::path& folder, SDL_Scancode opens, bool second_tab) {
    platform::SettingsFile file(folder / "picture.ini");
    FakeGame game;
    GameMenu menu(file, {}, game.story());
    press(menu, opens);
    if (second_tab) press(menu, SDL_SCANCODE_E);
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
    test_chapters();
    test_cheats(folder);
    test_go_to(folder);
    test_picture(folder, SDL_SCANCODE_F5, false);
    for (const bool chapters : {false, true}) test_picture(folder, SDL_SCANCODE_F6, chapters);
    std::filesystem::remove_all(folder);
    SDL_Quit();
    if (g_failures == 0) std::printf("ALL PASSED\n");
    return g_failures == 0 ? 0 : 1;
}
