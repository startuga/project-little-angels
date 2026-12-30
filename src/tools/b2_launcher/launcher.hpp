#pragma once

#include "canvas.hpp"
#include "install/installer.hpp"
#include "platform/options.hpp"
#include "sound.hpp"

#include <array>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

struct SDL_DialogFileFilter;
struct SDL_Window;

namespace b2::launcher {

enum class Action { Up, Down, Left, Right, Ok, Back, PreviousTab, NextTab };

// What the last used device calls the buttons
struct Buttons {
    std::string ok = "Enter", back = "Esc", previous_tab = "Q", next_tab = "E";
    bool gamepad = false;
};

// The menus: installs the game, changes its settings and starts it.
class Launcher {
public:
    Launcher(SDL_Window* window, std::filesystem::path program);
    ~Launcher();

    void press(Action action);
    void point(float x, float y);  // The mouse moved
    void click(float x, float y);
    void add_file(const std::filesystem::path& path);  // Dropped on the window or given to the program
    void close();                                      // Asks first while it is installing

    void update(double seconds);
    void draw(Canvas& canvas, const Buttons& buttons);
    bool finished() const { return finished_; }
    bool borders() const { return !settings_ || settings_->values().launcher_borders; }  // Of the window
    bool uses(float x, float y) const;  // Whether a click there does something

private:
    enum class Screen { Menu, Install, Options, Progress, Starting };
    enum class Entry { Play, Install, Rebuild, Options, Quit, GameOptions, LauncherOptions };
    enum Slot { kXci, kUpdate, kKeys, kFolder, kSlots };
    enum class Work { Install, Rebuild, Download };
    enum Answer { kYes, kNo, kLicense };
    struct Installation;
    struct GpuCheck;
    struct Message {
        std::string title, text;
        bool question = false;
        void (Launcher::*accepted)() = nullptr;
        std::string license = {};  // A page that a question can open. It stays open meanwhile.
        int answer = kNo;
        int answers() const { return license.empty() ? 2 : 3; }
    };
    struct Spot {  // Something the mouse can use
        Rect box;
        int index = -1;
        std::optional<Action> action;
        std::optional<platform::Category> tab = {};
    };

    void select(const Spot& spot);
    void show_menu(Entry selected);  // The one that has this entry
    void open_install();
    bool warn_about_gpu();
    void open_options(Entry page);
    void open_tab(platform::Category tab);
    void read_settings();
    void update_sound();
    void change_option(int direction);
    std::filesystem::path shortcut_target() const;
    std::filesystem::path own_shortcut() const;
    void change_shortcut();
    bool save_options();
    std::filesystem::path upscaler_path() const;  // Of the file that the chosen one needs, empty when it needs none
    void ask_about_upscaler();
    void download_upscaler();
    void remove_upscaler();
    void open_visual_cpp();
    void ask_for(const SDL_DialogFileFilter* kind, std::function<void(const std::filesystem::path&)> chosen);
    void choose_file(Slot slot);
    void set_slot(Slot slot, const std::filesystem::path& path);
    void start_installation();
    void open_rebuild();
    void start_rebuild(const std::filesystem::path& folder);
    void start_work(const std::filesystem::path& destination, Work kind, std::function<void(const install::InstallEvents&)> work);
    void stop_installation();
    void installation_ended();
    void play();
    void watch_game();
    void tell(std::string title, std::string text) { message_ = {.title = std::move(title), .text = std::move(text)}; }

    bool can_start() const;
    int rows() const;
    bool in_main_menu() const { return entries_.back() == Entry::Quit; }  // Not in the one behind OPTIONS
    void draw_menu(Canvas& canvas);
    void draw_install(Canvas& canvas);
    void draw_options(Canvas& canvas, const Buttons& buttons);
    void draw_tabs(Canvas& canvas, const Buttons& buttons);
    void draw_progress(Canvas& canvas);
    void draw_message(Canvas& canvas);
    void draw_hints(Canvas& canvas, const Buttons& buttons);

    SDL_Window* window_;
    std::filesystem::path program_, folder_;  // This program and where it is
    std::filesystem::path game_;              // Folder of the installed game, empty when there is none
    bool can_install_;

    Screen screen_ = Screen::Menu;
    std::vector<Entry> entries_;
    int selected_ = 0;
    float turn_ = 0;  // Where the main menu is on its way to `selected_`
    double seconds_ = 0;
    std::optional<Message> message_;
    std::vector<Spot> spots_;
    bool finished_ = false;
    bool quit_after_ = false;  // Once the installation has stopped

    std::array<std::filesystem::path, kSlots> slots_;
    std::array<std::string, kSlots> sizes_;
    std::shared_ptr<bool> dialog_open_ = std::make_shared<bool>(false);
    std::unique_ptr<Installation> installation_;
    std::unique_ptr<GpuCheck> gpu_check_;  // Only while it runs
    std::optional<std::string> gpu_problem_;  // Empty text when a card of this PC can run the game
    bool gpu_warned_ = false;

    std::unique_ptr<platform::SettingsFile> settings_;  // Of the installed game
    Entry options_page_ = Entry::GameOptions;
    platform::Category tab_ = platform::Category::Display;  // Of the game options
    std::vector<platform::Option> options_;                 // Of this page and tab
    std::filesystem::path shortcut_;         // On the desktop, empty when there is none
    u32 monitors_ = 1;
    platform::Upscaler asked_ = platform::Upscaler::Off;  // About its download, and the answer was not yes

    Sound sound_;

    void* game_process_ = nullptr;
    unsigned long game_id_ = 0;
};

}  // namespace b2::launcher
