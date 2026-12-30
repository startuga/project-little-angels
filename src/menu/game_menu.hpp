#pragma once

#include "menu/option_list.hpp"

#include <SDL3/SDL_video.h>

#include <array>
#include <filesystem>
#include <iterator>
#include <memory>
#include <string_view>
#include <vector>

// The game options over the game. It only knows the settings file: the graphics hold the game while it is open and follow what changes.
namespace b2::menu {

enum class UpscalerState { NextStart, Ready, CannotRun };

// What the game started with, because it decides which options can change while it runs
struct Running {
    std::array<UpscalerState, std::size(platform::kUpscalers)> upscalers{};  // The ones whose file was there are ready, if they can run
    std::filesystem::path upscaler_folder;
};

class GameMenu {
public:
    GameMenu(platform::SettingsFile& file, Running running) : file_(file), running_(std::move(running)) {}

    // What happens in the window of the game. True for what is only for the menu.
    bool take(const SDL_Event& event, SDL_Window* window);
    void update(double now);  // Repeats the direction that is held on a controller
    bool save() { return file_.save(); }  // Closing it does this too
    void set_upscaler(platform::Upscaler which, UpscalerState state) { running_.upscalers[static_cast<usize>(which)] = state; }
    void set_waits(bool waits) {  // The game does nothing else until the choice is there
        waits_ = waits;
        stale_ = true;
    }

    bool is_open() const { return open_; }
    bool uses_mouse() const { return mouse_; }  // It was the last one touched
    const platform::Settings& wanted() const { return file_.values(); }
    double changed_at() const { return changed_at_; }  // Seconds of SDL, of the last change
    std::string_view notice() const;                   // What it says about the selected option apart from its help, while it is open

    // It covers a part of the window. The pixels are those of Canvas::end, and `serial` is another number when they change.
    struct Picture {
        u32 x = 0, y = 0;
        Canvas::Size size;
        std::vector<u8> pixels;
        u32 serial = 0;
    };
    const Picture& picture(u32 window_width, u32 window_height);  // Throws std::runtime_error when Windows cannot draw it

private:
    void open(const Buttons& buttons);
    void close();
    void press(Action action);
    void go_to(platform::Category tab);
    void list();
    void draw();
    float draw_hint(float right, std::string_view text, std::string_view button, std::optional<Action> action);

    platform::SettingsFile& file_;
    Running running_;
    std::unique_ptr<Canvas> canvas_;
    Repeater repeater_;
    Buttons buttons_;
    bool open_ = false, mouse_ = false, not_saved_ = false, waits_ = false;
    platform::Category tab_ = platform::Category::Graphics;
    int selected_ = 0;
    std::vector<platform::Option> options_;
    std::vector<Spot> spots_;
    double changed_at_ = 0;
    bool stale_ = true;  // The picture
    float scale_ = 1, top_ = 0;  // From the space of the canvas to the pixels of the window
    Picture picture_;
};

}  // namespace b2::menu
