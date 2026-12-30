#include "launcher.hpp"

#include "common/product.hpp"
#include "gfx/gpu_caps.hpp"
#include "install/download.hpp"
#include "platform/upscaler_files.hpp"
#include "shortcut.hpp"

#include <SDL3/SDL.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <fstream>
#include <mutex>
#include <thread>

namespace b2::launcher {

namespace fs = std::filesystem;

namespace {

constexpr const char* kLogFile = "b2recomp.log";
// These two options are not in the settings file
constexpr std::string_view kShortcut = "shortcut", kUpscalerFile = "upscaler_file";

constexpr Color kBright{0.72f, 0.95f, 1.0f, 1};
constexpr Color kDim{0.42f, 0.66f, 0.76f, 1};
constexpr Color kGold{0.90f, 0.74f, 0.38f, 1};
constexpr Color kSoft{0.80f, 0.85f, 1.0f, 1};

constexpr float kRowLeft = 100, kRowWidth = 1080;
constexpr int kTabs = static_cast<int>(platform::Category::Launcher);  // All before it are about the game

std::string upper(std::string_view text) {
    std::string out(text);
    for (char& c : out) c = static_cast<char>(SDL_toupper(c));
    return out;
}

std::string upper_extension(const fs::path& path) {
    std::string e = path.extension().string();
    std::ranges::transform(e, e.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return e;
}

std::string size_text(u64 bytes) {
    char text[32];
    if (bytes >= 1'000'000'000) std::snprintf(text, sizeof(text), "%.1f GB", static_cast<double>(bytes) / 1e9);
    else if (bytes >= 1'000'000) std::snprintf(text, sizeof(text), "%.0f MB", static_cast<double>(bytes) / 1e6);
    else std::snprintf(text, sizeof(text), "%.0f KB", std::max(static_cast<double>(bytes) / 1e3, 1.0));
    return text;
}

// Where the installer writes down where it put the game. It is with the data of the Windows user, so that the folder of a
// newer version finds the game too, and so that a folder that is given to somebody else does not tell anything about this PC.
fs::path remember_file() {
    char* folder = SDL_GetPrefPath(nullptr, "b2recomp");
    const fs::path file = folder ? fs::path(folder) / "installed_to.txt" : fs::path();
    SDL_free(folder);
    return file;
}

// The resolutions of the monitor that shows `area`. SDL can list them too, but it takes over a second.
std::vector<platform::ScreenSize> monitor_modes(const SDL_Rect& area) {
    std::vector<platform::ScreenSize> out;
    const HMONITOR monitor = MonitorFromPoint({area.x + area.w / 2, area.y + area.h / 2}, MONITOR_DEFAULTTONEAREST);
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(monitor, reinterpret_cast<MONITORINFO*>(&info))) return out;
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    for (DWORD i = 0; EnumDisplaySettingsW(info.szDevice, i, &mode); ++i) out.push_back({mode.dmPelsWidth, mode.dmPelsHeight});
    return out;
}

// The main menu is a wheel, unless it is so short that everything fits below
float shorter_way(float away, int count) {
    if (count <= 2) return away;
    return away - static_cast<float>(count) * std::round(away / static_cast<float>(count));
}

bool has_window(DWORD process) {
    struct Search {
        DWORD process;
        bool found;
    } search{process, false};
    EnumWindows([](HWND window, LPARAM data) -> BOOL {
        auto& s = *reinterpret_cast<Search*>(data);
        DWORD owner = 0;
        GetWindowThreadProcessId(window, &owner);
        s.found = owner == s.process && IsWindowVisible(window);
        return !s.found;
    }, reinterpret_cast<LPARAM>(&search));
    return search.found;
}

}  // namespace

// Runs in its own thread, so that the window keeps answering
struct Launcher::Installation {
    std::atomic<bool> cancel = false;
    std::atomic<bool> ended = false;
    std::atomic<float> fraction = 0;
    std::atomic<install::InstallStep> step = install::InstallStep::Extract;
    bool cancelled = false;  // This and `error` are for after `ended`
    std::string error;
    fs::path destination;
    Work kind = Work::Install;
    std::thread thread;

    ~Installation() {
        cancel = true;
        if (thread.joinable()) thread.join();
    }
};

// Starting the driver of the graphics card can take a moment, so this has its own thread too
struct Launcher::GpuCheck {
    std::atomic<bool> ended = false;
    std::string problem;  // For after `ended`
    std::jthread thread{[this] {
        problem = gfx::check_this_pc();
        ended = true;
    }};
};

Launcher::Launcher(SDL_Window* window, fs::path program)
    : window_(window), program_(std::move(program)), folder_(program_.parent_path()), can_install_(install::has_engine(folder_)) {
    std::error_code ec;
    fs::path installed = folder_;
    if (can_install_) {
        std::ifstream in(remember_file());
        std::string line;
        std::getline(in, line);
        installed = line;
    }
    if (!installed.empty() && fs::exists(installed / install::kGameProgram, ec)) game_ = installed;
    read_settings();
    show_menu(Entry::Play);
    if (game_.empty() && !can_install_) {
        tell("Nothing to start", "This folder has neither the game nor what is needed to install it.\nExtract the whole installer first.");
    }
}

Launcher::~Launcher() {
    if (game_process_) CloseHandle(game_process_);
}

void Launcher::show_menu(Entry selected) {
    entries_.clear();
    if (selected == Entry::GameOptions || selected == Entry::LauncherOptions) {
        entries_ = {Entry::GameOptions, Entry::LauncherOptions};
    } else {
        if (!game_.empty()) entries_.insert(entries_.end(), {Entry::Play, Entry::Options});
        if (can_install_) entries_.insert(entries_.end(), {Entry::Install, Entry::Rebuild});
        entries_.push_back(Entry::Quit);
    }
    screen_ = Screen::Menu;
    const auto it = std::ranges::find(entries_, selected);
    selected_ = it == entries_.end() ? 0 : static_cast<int>(it - entries_.begin());
    turn_ = static_cast<float>(selected_);
}

int Launcher::rows() const {
    switch (screen_) {
        case Screen::Menu: return static_cast<int>(entries_.size());
        case Screen::Install: return kSlots + 1;
        case Screen::Options: return static_cast<int>(options_.size());
        default: return 0;
    }
}

// ---- Input ----

void Launcher::press(Action action) {
    if (*dialog_open_) return;  // Windows takes a moment to block this window
    if (message_) {
        if (message_->question && (action == Action::Left || action == Action::Right)) {
            const int next = std::clamp(message_->answer + (action == Action::Left ? -1 : 1), 0, message_->answers() - 1);
            if (message_->answer != next) sound_.play(Effect::Move);
            message_->answer = next;
        }
        if (action != Action::Ok && action != Action::Back) return;
        sound_.play(action == Action::Ok ? Effect::Enter : Effect::Back);
        if (message_->question && message_->answer == kLicense && action == Action::Ok) {
            SDL_OpenURL(message_->license.c_str());
            return;
        }
        const Message message = *message_;
        message_.reset();
        if (message.accepted && action == Action::Ok && (message.answer == kYes || !message.question)) (this->*message.accepted)();
        else quit_after_ = false;
        return;
    }
    if (const int count = rows(), before = selected_; count > 0) {
        if (action == Action::Up) selected_ = (selected_ + count - 1) % count;
        if (action == Action::Down) selected_ = (selected_ + 1) % count;
        if (action == Action::Back && screen_ == Screen::Menu && in_main_menu()) selected_ = count - 1;  // Quit is the last one
        if (selected_ != before) sound_.play(Effect::Move);
    }
    switch (screen_) {
        case Screen::Menu:
            if (action == Action::Back && !in_main_menu()) {
                sound_.play(Effect::Back);
                show_menu(Entry::Options);
            }
            if (action != Action::Ok) break;
            sound_.play(entries_[static_cast<usize>(selected_)] == Entry::Quit ? Effect::Back : Effect::Enter);
            switch (entries_[static_cast<usize>(selected_)]) {
                case Entry::Play: play(); break;
                case Entry::Options: show_menu(Entry::GameOptions); break;
                case Entry::GameOptions:
                case Entry::LauncherOptions: open_options(entries_[static_cast<usize>(selected_)]); break;
                case Entry::Install: open_install(); break;
                case Entry::Rebuild: open_rebuild(); break;
                case Entry::Quit: finished_ = true; break;
            }
            break;
        case Screen::Install:
            if (action == Action::Back) {
                sound_.play(Effect::Back);
                show_menu(Entry::Install);
            }
            if (action != Action::Ok || (selected_ == kSlots && !can_start())) break;
            sound_.play(Effect::Enter);
            if (selected_ < kSlots) choose_file(static_cast<Slot>(selected_));
            else if (!warn_about_gpu()) start_installation();
            break;
        case Screen::Options:
            if (action == Action::Left) change_option(-1);
            if (action == Action::Right || action == Action::Ok) change_option(1);
            if (action == Action::PreviousTab || action == Action::NextTab) {
                open_tab(static_cast<platform::Category>((static_cast<int>(tab_) + (action == Action::NextTab ? 1 : kTabs - 1)) % kTabs));
            }
            if (action == Action::Back) {
                sound_.play(Effect::Back);
                if (!save_options()) break;
                show_menu(options_page_);
                if (std::error_code ec; options_page_ == Entry::GameOptions && asked_ != settings_->values().upscaler && !upscaler_path().empty() &&
                                        !fs::exists(upscaler_path(), ec)) {
                    ask_about_upscaler();
                }
            }
            break;
        case Screen::Progress:
            if (action == Action::Back && !installation_->cancel) {
                sound_.play(Effect::Back);
                if (installation_->kind == Work::Download) {
                    stop_installation();
                    break;
                }
                const bool extracting = installation_->step == install::InstallStep::Extract, rebuild = installation_->kind == Work::Rebuild;
                message_ = {.title = rebuild ? "Stop the rebuild?" : "Stop the installation?",
                            .text = rebuild      ? "The installed game stays as it was."
                                    : extracting ? "What was extracted from the game until now will be deleted."
                                                 : "What was already extracted from the game stays for the next time.",
                            .question = true, .accepted = &Launcher::stop_installation};
            }
            break;
        case Screen::Starting: break;
    }
}

void Launcher::select(const Spot& spot) {
    if (spot.index < 0) return;
    if (message_) message_->answer = spot.index;
    else selected_ = spot.index;
}

void Launcher::point(float x, float y) {
    // The main menu turns towards the selection: following the mouse would move the entry away from it
    if (screen_ == Screen::Menu && !message_) return;
    const auto chosen = [&] { return std::pair(selected_, message_ ? message_->answer : 0); };
    const auto before = chosen();
    for (const Spot& s : spots_) {
        if (s.box.contains(x, y)) select(s);
    }
    if (chosen() != before) sound_.play(Effect::Move);
}

bool Launcher::uses(float x, float y) const {
    return std::ranges::any_of(spots_, [&](const Spot& s) { return s.box.contains(x, y); });
}

void Launcher::click(float x, float y) {
    const std::vector<Spot> spots = spots_;  // The action may change what is on the screen
    for (auto s = spots.rbegin(); s != spots.rend(); ++s) {
        if (!s->box.contains(x, y)) continue;
        select(*s);
        if (s->action) press(*s->action);
        if (s->tab) open_tab(*s->tab);
        return;
    }
}

void Launcher::close() {
    if (screen_ != Screen::Progress) {
        if (screen_ == Screen::Options) save_options();
        finished_ = true;
        return;
    }
    quit_after_ = true;
    if (!installation_->cancel) {
        message_.reset();
        press(Action::Back);
        quit_after_ = true;
    }
}

// ---- Installing ----

void Launcher::open_install() {
    screen_ = Screen::Install;
    for (selected_ = 0; selected_ < kSlots && !slots_[static_cast<usize>(selected_)].empty();) ++selected_;  // On to what is missing
    if (!gpu_check_ && !gpu_problem_) gpu_check_ = std::make_unique<GpuCheck>();
}

// Says once, before the long work, that the game would not start on this PC. It does not forbid to install: a newer driver
// may be all that is needed. Returns whether there is a message now.
bool Launcher::warn_about_gpu() {
    if (gpu_check_) {
        gpu_check_->thread.join();
        gpu_problem_ = std::move(gpu_check_->problem);
        gpu_check_.reset();
    }
    if (gpu_warned_ || !gpu_problem_ || gpu_problem_->empty()) return false;
    gpu_warned_ = true;
    tell("Before you install", *gpu_problem_ + "\n\nYou can install the game now, but it will not start until this is solved.");
    return true;
}

// Lets the user choose a file of this kind, or a folder when no kind is given
void Launcher::ask_for(const SDL_DialogFileFilter* kind, std::function<void(const fs::path&)> chosen) {
    struct Request {
        Launcher* launcher;
        std::weak_ptr<bool> open;  // Gone together with the launcher
        std::function<void(const fs::path&)> chosen;
        std::string path;
        std::string error;
    };
    // The dialog runs in another thread; what was chosen comes back through the event loop
    const SDL_DialogFileCallback answered = [](void* data, const char* const* files, int) {
        auto* request = static_cast<Request*>(data);
        if (!files) request->error = SDL_GetError();
        else if (*files) request->path = *files;
        SDL_RunOnMainThread([](void* d) {
            const std::unique_ptr<Request> r(static_cast<Request*>(d));
            const std::shared_ptr<bool> open = r->open.lock();
            if (!open) return;
            *open = false;
            if (!r->error.empty()) r->launcher->tell("The dialog did not open", r->error);
            else if (!r->path.empty()) r->chosen(r->path);
        }, request, false);
    };
    auto* request = new Request{this, dialog_open_, std::move(chosen), {}, {}};
    *dialog_open_ = true;
    if (kind) SDL_ShowOpenFileDialog(answered, request, window_, kind, 1, nullptr, false);
    else SDL_ShowOpenFolderDialog(answered, request, window_, nullptr, false);
}

void Launcher::choose_file(Slot slot) {
    static constexpr SDL_DialogFileFilter kFilters[] = {{"Cartridge dump (*.xci)", "xci"}, {"Update dump (*.nsp)", "nsp"}, {"Console keys (*.keys)", "keys"}};
    ask_for(slot == kFolder ? nullptr : &kFilters[slot], [this, slot](const fs::path& path) { set_slot(slot, path); });
}

void Launcher::set_slot(Slot slot, const fs::path& path) {
    const auto index = static_cast<usize>(slot);
    std::error_code ec;
    if (slot == kFolder) {
        try {
            slots_[index] = install::destination_in(path, folder_);
        } catch (const std::exception& e) {
            tell("Choose another folder", e.what());
            return;
        }
        const fs::space_info space = fs::space(slots_[index].root_path(), ec);
        sizes_[index] = ec ? "" : size_text(space.available) + " free";
    } else {
        slots_[index] = path;
        const u64 size = fs::file_size(path, ec);
        sizes_[index] = ec ? "" : size_text(size);
    }
    if (screen_ == Screen::Install) open_install();
}

void Launcher::add_file(const fs::path& path) {
    if (!can_install_ || installation_ || message_ || screen_ == Screen::Starting) return;
    std::error_code ec;
    const std::string extension = upper_extension(path);
    std::optional<Slot> slot;
    if (fs::is_directory(path, ec)) slot = kFolder;
    else if (extension == ".XCI") slot = kXci;
    else if (extension == ".NSP") slot = kUpdate;
    else if (extension == ".KEYS") slot = kKeys;
    if (screen_ == Screen::Options && !save_options()) return;
    open_install();
    if (slot) set_slot(*slot, fs::absolute(path));
    else tell("This file is not needed", path.filename().string() + " is not an .xci, an .nsp or a .keys file.");
}

bool Launcher::can_start() const {
    return std::ranges::none_of(slots_, [](const fs::path& p) { return p.empty(); });
}

void Launcher::start_installation() {
    const install::InstallRequest request{.xci = slots_[kXci], .update = slots_[kUpdate], .keys = slots_[kKeys], .destination = slots_[kFolder]};
    start_work(request.destination, Work::Install, [request, program = program_](const install::InstallEvents& events) { install::install_game(request, program, events); });
}

// The game that this launcher knows, or else the one that the user shows
void Launcher::open_rebuild() {
    if (!game_.empty()) start_rebuild(game_);
    else ask_for(nullptr, [this](const fs::path& folder) { start_rebuild(folder); });
}

void Launcher::start_rebuild(const fs::path& folder) {
    try {
        const fs::path game = install::installed_in(folder);
        start_work(game, Work::Rebuild, [game, program = program_](const install::InstallEvents& events) { install::rebuild_game(game, program, events); });
    } catch (const install::InstallError& e) {
        tell("Nothing to rebuild", e.what());
    }
}

void Launcher::start_work(const fs::path& destination, Work kind, std::function<void(const install::InstallEvents&)> work) {
    installation_ = std::make_unique<Installation>();
    installation_->destination = destination;
    installation_->kind = kind;
    if (kind == Work::Rebuild) installation_->step = install::InstallStep::Build;
    installation_->thread = std::thread([state = installation_.get(), work = std::move(work)] {
        SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED);  // The computer does not go to sleep meanwhile
        try {
            work({
                .progress = [&](install::InstallStep step, u64 done, u64 total) {
                    const float extract_part = state->kind == Work::Install ? 0.2f : state->kind == Work::Rebuild ? 0.0f : 1.0f;  // Compiling takes most of the time
                    const float part = static_cast<float>(done) / static_cast<float>(std::max<u64>(total, 1));
                    state->step = step;
                    state->fraction = step == install::InstallStep::Extract ? part * extract_part : extract_part + part * (1 - extract_part);
                },
                .cancelled = [&] { return state->cancel.load(); },
            });
        } catch (const install::InstallCancelled&) {
            state->cancelled = true;
        } catch (const std::exception& e) {
            state->error = e.what();
        }
        state->ended = true;
    });
    screen_ = Screen::Progress;
}

void Launcher::stop_installation() {
    if (installation_) installation_->cancel = true;
}

void Launcher::installation_ended() {
    const std::unique_ptr<Installation> done = std::move(installation_);
    done->thread.join();
    message_.reset();
    if (quit_after_) finished_ = true;
    if (done->kind == Work::Download) {
        tab_ = platform::Category::Graphics;
        open_options(Entry::GameOptions);
        const auto row = std::ranges::find(options_, kUpscalerFile, &platform::Option::key);
        if (row != options_.end()) selected_ = static_cast<int>(row - options_.begin());
        if (!done->error.empty()) tell("The download failed", done->error);
        const platform::UpscalerFile* const file = platform::file_of(settings_->values().upscaler);
        if (done->error.empty() && !done->cancelled && file && file->needs_visual_cpp && !install::has_visual_cpp()) {
            message_ = {.title = "One more thing is missing",
                        .text = std::string(file->label) + " also needs the newest Microsoft Visual C++ Redistributable (x64), which this PC does not have.\n\nOpen the page of Microsoft where it is?",
                        .question = true, .accepted = &Launcher::open_visual_cpp};
        }
        return;
    }
    const bool rebuild = done->kind == Work::Rebuild;
    if (rebuild) {
        show_menu(Entry::Rebuild);
    } else {
        screen_ = Screen::Install;
        selected_ = kSlots;
    }
    if (done->cancelled) return;
    if (!done->error.empty()) {
        tell(rebuild ? "The game was not rebuilt" : "The game was not installed", done->error);
        return;
    }
    game_ = done->destination;
    std::ofstream(remember_file()) << game_.string() << "\n";
    read_settings();
    show_menu(Entry::Play);
    if (rebuild) {
        tell("The game is rebuilt", game_.string() + "\n\nIt has the version of this launcher now. Your saves and options are as they were.");
        return;
    }
    tell("The game is installed", game_.string() + "\n\nFrom now on you can open " + std::string(install::kLauncherProgram) +
                                  " in that folder. The folder of the installer is no longer needed.");
}

// ---- Options ----

void Launcher::read_settings() {
    if (!game_.empty()) settings_ = std::make_unique<platform::SettingsFile>(game_ / install::kSettingsFile);
}

void Launcher::open_options(Entry page) {
    read_settings();
    options_page_ = page;
    if (page == Entry::LauncherOptions) shortcut_ = own_shortcut();
    screen_ = Screen::Options;
    selected_ = 0;
    change_option(0);
}

void Launcher::open_tab(platform::Category tab) {
    if (options_page_ != Entry::GameOptions || tab == tab_) return;
    sound_.play(Effect::Move);
    tab_ = tab;
    selected_ = 0;
    change_option(0);
}

void Launcher::change_option(int direction) {
    if (direction != 0) {
        const platform::Option& o = options_[static_cast<usize>(selected_)];
        const usize count = o.choices.size();
        if (count == 1) return;
        const usize next = (o.current + (direction > 0 ? 1 : count - 1)) % count;
        sound_.play(Effect::Move);
        if (o.key == kShortcut) change_shortcut();
        else if (o.key == kUpscalerFile) ask_about_upscaler();
        else settings_->set(o.section, o.key, o.choices[next].value);
    }
    // The list is made again, because the resolutions depend on the monitor
    const platform::Settings& s = settings_->values();
    SDL_Rect area{0, 0, 1280, 720};
    int count = 0;
    if (SDL_DisplayID* displays = SDL_GetDisplays(&count)) {
        monitors_ = static_cast<u32>(std::max(count, 1));
        if (count > 0) SDL_GetDisplayBounds(displays[s.monitor <= monitors_ ? s.monitor - 1 : 0], &area);
        SDL_free(displays);
    }
    options_ = platform::list_options(s, monitors_, {static_cast<u32>(area.w), static_cast<u32>(area.h)}, monitor_modes(area));
    std::erase_if(options_, [&](const platform::Option& o) {
        // They come after the option they depend on, so the chosen row stays
        if (o.key.starts_with("hdr_") && s.hdr == platform::Hdr::Off) return true;
        if (o.key.starts_with("upscaler_") && s.upscaler == platform::Upscaler::Off) return true;
        return o.category != (options_page_ == Entry::LauncherOptions ? platform::Category::Launcher : tab_);
    });
    if (const auto quality = std::ranges::find(options_, "upscaler_quality", &platform::Option::key); quality != options_.end()) {
        std::error_code ec;
        const std::string size = " (" + size_text(platform::file_of(s.upscaler)->size) + ")";
        const bool there = fs::exists(upscaler_path(), ec);
        options_.insert(quality + 1, {quality->category, {}, kUpscalerFile, "Upscaler File", there ? "It is in the folder of the game. Choose this to remove it."
                                                                                  : "Until it is downloaded, the game runs as with Off. Choose this to download it.",
                                      {{"no", "Not Downloaded" + size}, {"yes", "Downloaded" + size}}, there ? usize{1} : usize{0}});
    }
    if (options_page_ == Entry::LauncherOptions) {
        options_.push_back({platform::Category::Launcher, {}, kShortcut, "Desktop Shortcut", "Opens this launcher from the desktop.", {{"on", "On"}, {"off", "Off"}}, shortcut_.empty() ? usize{1} : usize{0}});
    }
    selected_ = std::min(selected_, static_cast<int>(options_.size()) - 1);  // After changes that could not be saved there may be fewer
}

// The launcher that is with the game. The one of the installer may be thrown away once the game is installed.
fs::path Launcher::shortcut_target() const {
    std::error_code ec;
    const fs::path installed = game_ / install::kLauncherProgram;
    return fs::exists(installed, ec) ? installed : program_;
}

// It opens this launcher when it was made before the game was installed
fs::path Launcher::own_shortcut() const {
    const fs::path desktop = desktop_folder(), found = find_shortcut(desktop, shortcut_target());
    return found.empty() ? find_shortcut(desktop, program_) : found;
}

void Launcher::change_shortcut() {
    const fs::path desktop = desktop_folder();
    if (shortcut_.empty()) {
        if (!desktop.empty()) shortcut_ = create_shortcut(desktop, shortcut_target(), fs::path(kProductName).wstring());
        if (shortcut_.empty()) tell("The shortcut was not created", "Windows did not allow it in\n" + desktop.string());
        return;
    }
    std::error_code ec;
    fs::remove(shortcut_, ec);
    if (ec) tell("The shortcut was not removed", "Windows did not allow to delete\n" + shortcut_.string());
    else shortcut_ = own_shortcut();  // There may be another one
}

bool Launcher::save_options() {
    if (settings_->save()) return true;
    tell("The options were not saved", "Could not write " + settings_->path().string() + ".");
    settings_ = std::make_unique<platform::SettingsFile>(settings_->path());  // Back to what the file has
    change_option(0);
    return false;
}

// ---- The files of the upscalers ----

fs::path Launcher::upscaler_path() const {
    const platform::UpscalerFile* const file = platform::file_of(settings_->values().upscaler);
    return file ? settings_->path().parent_path() / platform::kUpscalerFolder / file->name : fs::path();
}

void Launcher::ask_about_upscaler() {
    const platform::UpscalerFile& file = *platform::file_of(settings_->values().upscaler);
    const std::string label(file.label), owner(file.owner), what = std::string(file.name) + " (" + size_text(file.size) + ")";
    std::error_code ec;
    if (fs::exists(upscaler_path(), ec)) {
        message_ = {.title = "Remove " + label + "?", .text = what + " is deleted from the folder of the game.\n\nIt can be downloaded again at any time.",
                    .question = true, .accepted = &Launcher::remove_upscaler};
        return;
    }
    asked_ = file.which;
    message_ = {.title = "Download " + label + "?",
                .text = what + "\nfrom " + std::string(file.source) + "\n\nIt belongs to " + owner + " and is not part of this program. With YES you accept its license.",
                .question = true, .accepted = &Launcher::download_upscaler, .license = std::string(file.license)};
}

void Launcher::download_upscaler() {
    if (!save_options()) return;
    const platform::UpscalerFile& file = *platform::file_of(settings_->values().upscaler);
    const install::RemoteFile remote{.url = std::string(file.url), .size = file.size, .sha256 = std::string(file.sha256)};
    start_work(upscaler_path(), Work::Download, [remote, path = upscaler_path()](const install::InstallEvents& events) {
        install::download_file(remote, path, [&](u64 done) { events.progress(install::InstallStep::Extract, done, remote.size); }, events.cancelled);
    });
}

void Launcher::remove_upscaler() {
    const fs::path path = upscaler_path();
    std::error_code ec;
    fs::remove(path, ec);
    if (ec) tell("The file was not removed", "Windows did not allow to delete\n" + path.string() + "\n\nIs the game still open?");
    fs::remove(path.parent_path(), ec);  // Only when nothing else is in it
    change_option(0);
}

void Launcher::open_visual_cpp() { SDL_OpenURL("https://learn.microsoft.com/cpp/windows/latest-supported-vc-redist"); }

// ---- Playing ----

void Launcher::play() {
    const fs::path program = game_ / install::kGameProgram;
    SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
    const HANDLE log = !settings_->values().log ? INVALID_HANDLE_VALUE
                                                : CreateFileW((game_ / kLogFile).c_str(), GENERIC_WRITE, FILE_SHARE_READ, &inherit, CREATE_ALWAYS,
                                                              FILE_ATTRIBUTE_NORMAL, nullptr);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    if (log != INVALID_HANDLE_VALUE) {
        startup.dwFlags = STARTF_USESTDHANDLES;
        startup.hStdOutput = startup.hStdError = log;
    }
    std::wstring command = L"\"" + program.wstring() + L"\"";
    PROCESS_INFORMATION process{};
    const BOOL ok = CreateProcessW(program.c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, game_.c_str(), &startup, &process);
    const DWORD error = GetLastError();
    if (log != INVALID_HANDLE_VALUE) CloseHandle(log);
    if (!ok) {
        tell("The game did not start", "Windows could not open " + program.string() + " (error " + std::to_string(error) + ").");
        return;
    }
    CloseHandle(process.hThread);
    game_process_ = process.hProcess;
    game_id_ = process.dwProcessId;
    screen_ = Screen::Starting;
}

// The launcher leaves when the window of the game is there
void Launcher::watch_game() {
    if (has_window(game_id_)) {
        finished_ = true;
        return;
    }
    if (WaitForSingleObject(game_process_, 0) == WAIT_TIMEOUT) return;
    CloseHandle(game_process_);
    game_process_ = nullptr;
    show_menu(Entry::Play);
    tell("The game closed", "It ended before showing its window. " +
                                (settings_->values().log ? "The reason may be in\n" + (game_ / kLogFile).string()
                                                         : std::string("To find out why, turn on Log in the options of the launcher and play again.")));
}

// The background is only heard while this window is used, not while something else is done during a long installation
void Launcher::update_sound() {
    const platform::Settings s = settings_ ? settings_->values() : platform::Settings{};
    const float volume = s.mute ? 0.0f : static_cast<float>(s.volume) / 100;
    const bool used = *dialog_open_ || (SDL_GetWindowFlags(window_) & SDL_WINDOW_INPUT_FOCUS) != 0;
    sound_.set_levels(s.launcher_ambience && used && screen_ != Screen::Starting ? volume : 0, s.launcher_menu_sounds ? volume : 0);
}

void Launcher::update(double seconds) {
    const float elapsed = static_cast<float>(std::min(seconds - seconds_, 0.1));
    seconds_ = seconds;
    update_sound();
    if (screen_ == Screen::Progress && installation_->ended) installation_ended();
    if (screen_ == Screen::Starting) watch_game();
    // Not behind a file dialog: what is chosen there may bring another message, which would take the place of this one
    if (screen_ == Screen::Install && !message_ && !*dialog_open_ && gpu_check_ && gpu_check_->ended) warn_about_gpu();
    if (screen_ == Screen::Menu) {
        const float way = shorter_way(static_cast<float>(selected_) - turn_, rows());
        turn_ += way * (1 - std::exp(-elapsed * 14));
        if (std::abs(way) < 0.002f) turn_ = static_cast<float>(selected_);
    }
}

// ---- Drawing ----

void Launcher::draw(Canvas& canvas, const Buttons& buttons) {
    spots_.clear();
    switch (screen_) {
        case Screen::Menu: if (!message_) draw_menu(canvas); break;
        case Screen::Install: if (!message_) draw_install(canvas); break;
        case Screen::Options: if (!message_) draw_options(canvas, buttons); break;
        case Screen::Progress: if (!message_) draw_progress(canvas); break;
        case Screen::Starting:
            canvas.magic_circle(kWidth / 2, kHeight / 2, 560, 0.28f);
            canvas.menu_entry("LOADING", kHeight / 2, 44, 1, 1);
            break;
    }
    if (message_) draw_message(canvas);
    draw_hints(canvas, buttons);
}

void Launcher::draw_menu(Canvas& canvas) {
    if (in_main_menu()) canvas.page_title(upper(kProductName));
    const auto name = [](Entry e) {
        switch (e) {
            case Entry::Play: return "PLAY";
            case Entry::Options: return "OPTIONS";
            case Entry::Install: return "INSTALL";
            case Entry::Rebuild: return "REBUILD";
            case Entry::GameOptions: return "GAME";
            case Entry::LauncherOptions: return "LAUNCHER";
            default: return "QUIT";
        }
    };
    const int count = rows();
    const float limit = count == 3 ? 1.5f : 2.5f;  // Further away they are not seen
    const auto show = [&](int i, float away) {
        const float distance = std::abs(away);
        if (distance >= limit) return;
        const float first = std::min(distance, 1.0f), second = std::clamp(distance - 1, 0.0f, 1.0f);
        const float y = 326 + (away < 0 ? -1.0f : 1.0f) * (first * (away < 0 ? 116.0f : 140.0f) + second * 46);
        const float size = 62 - 24 * first - 14 * second;
        const float opacity = (1 - 0.35f * first - 0.35f * second) * std::min((limit - distance) * 2, 1.0f);
        canvas.menu_entry(name(entries_[static_cast<usize>(i)]), y, size, 1 - first, opacity);
        spots_.push_back({{kWidth / 2 - 230, y - size * 0.7f, 460, size * 1.4f}, i, Action::Ok});
    };
    for (int i = 0; i < count; ++i) show(i, shorter_way(static_cast<float>(i) - turn_, count));
    const auto help = [&]() -> std::string {
        switch (entries_[static_cast<usize>(selected_)]) {
            case Entry::Play: return "Start the game.";
            case Entry::Options: return "Options of the game and of this launcher.";
            case Entry::GameOptions: return "The screen, the graphics, the sound and the controls of the game.";
            case Entry::LauncherOptions: return "The sounds, the window and the shortcut of this launcher, and the log of the game.";
            case Entry::Install: return game_.empty() ? "Install the game from your own dumps." : "Install the game again or in another folder.";
            case Entry::Rebuild: return game_.empty() ? "Bring an installed game to this version: choose its folder." : "Bring the installed game to this version, without the dumps.";
            default: return "Close the launcher.";
        }
    }();
    canvas.text(help, {140, 552, 1000, 44}, {.size = 25, .color = {0.90f, 0.90f, 1, 1}, .align = Align::Center, .spacing = 1.6f, .shorten = true});
    if (!game_.empty()) canvas.text(game_.string(), {40, 640, 760, 30}, {.size = 15, .color = {0.36f, 0.50f, 0.68f, 1}, .shorten = true});
}

void Launcher::draw_install(Canvas& canvas) {
    canvas.magic_circle(kWidth / 2, 355, 560, 0.30f);
    canvas.page_title("INSTALL");
    static constexpr const char* kNames[kSlots] = {"CARTRIDGE", "UPDATE", "KEYS", "FOLDER"};
    static constexpr const char* kEmpty[kSlots] = {"Dump of the cartridge (.xci)", "Dump of the v1.2.0 update (.nsp)", "Keys of your console (prod.keys)", "Where to install"};
    constexpr float kTop = 128, kStep = 98, kRowHeight = 78;
    for (int i = 0; i < kSlots; ++i) {
        const auto index = static_cast<usize>(i);
        const bool on = selected_ == i, filled = !slots_[index].empty();
        const Rect box{kRowLeft, kTop + kStep * static_cast<float>(i), kRowWidth, kRowHeight};
        canvas.row(box, on);
        canvas.row_number(i + 1, box.x + 77, box.y + kRowHeight / 2, on);
        canvas.text(kNames[i], {box.x + 170, box.y + 8, 400, 24}, {.size = 17, .color = on ? kBright : kDim, .spacing = 2.4f});
        const std::string value = !filled ? kEmpty[i] : i == kFolder ? slots_[index].string() : slots_[index].filename().string();
        canvas.text(value, {box.x + 170, box.y + 32, 690, 38}, {.size = 25, .color = on ? kBright : filled ? Color{0.58f, 0.80f, 0.92f, 1} : kDim, .shorten = true});
        canvas.text(filled ? sizes_[index] : "NOT CHOSEN", {box.x + 860, box.y, 150, kRowHeight},
                    {.size = filled ? 20.0f : 14.0f, .color = filled ? kGold : kDim, .align = Align::Right, .spacing = filled ? 0.0f : 1.5f, .shorten = true});
        spots_.push_back({box, i, Action::Ok});
    }
    const bool on = selected_ == kSlots, ready = can_start();
    canvas.menu_entry("START", 560, on ? 42.0f : 34.0f, on && ready ? 1.0f : 0.35f, ready ? 1.0f : 0.45f);
    spots_.push_back({{kWidth / 2 - 160, 526, 320, 68}, kSlots, Action::Ok});
    const std::string help = on && !ready          ? "Choose the three files and the folder first."
                             : on                  ? "The game is translated and compiled on this computer. It needs 16 GB and some minutes."
                             : selected_ == kFolder ? "The game gets a folder of its own."
                                                    : "The files can also be dropped on this window.";
    canvas.text(help, {140, 598, 1000, 34}, {.size = 19, .color = kSoft, .align = Align::Center, .spacing = 0.8f, .shorten = true});
}

void Launcher::draw_tabs(Canvas& canvas, const Buttons& buttons) {
    constexpr float kTop = 98, kTall = 36, kKey = 34, kSide = 56;
    constexpr float kTabWidth = (kRowWidth - 2 * kSide) / kTabs;
    for (int i = 0; i < kTabs; ++i) {
        const auto tab = static_cast<platform::Category>(i);
        const Rect box{kRowLeft + kSide + kTabWidth * static_cast<float>(i), kTop, kTabWidth, kTall};
        if (tab == tab_) canvas.row(box, true);
        canvas.text(upper(platform::kCategoryNames[i]), box, {.size = 19, .color = tab == tab_ ? kBright : kDim, .align = Align::Center, .spacing = 1.6f, .shorten = true});
        spots_.push_back({box, -1, std::nullopt, tab});
    }
    const Rect previous{kRowLeft + 10, kTop + 7, kKey, 22}, next{kRowLeft + kRowWidth - 10 - kKey, kTop + 7, kKey, 22};
    canvas.key(buttons.previous_tab, previous);
    canvas.key(buttons.next_tab, next);
    spots_.push_back({previous, -1, Action::PreviousTab});
    spots_.push_back({next, -1, Action::NextTab});
}

void Launcher::draw_options(Canvas& canvas, const Buttons& buttons) {
    const bool tabs = options_page_ == Entry::GameOptions;
    canvas.magic_circle(kWidth / 2, 355, 560, 0.30f);
    canvas.page_title(tabs ? "GAME OPTIONS" : "LAUNCHER OPTIONS");
    if (tabs) draw_tabs(canvas, buttons);
    const float top = tabs ? 156 : 112;
    constexpr float kBottom = 582;
    constexpr float kGap = 6;  // Between the rows. The tails of the letters may use it.
    const float step = std::min(48.0f, (kBottom - top) / static_cast<float>(options_.size())), row_height = step - kGap;
    const float letters = std::min(23.0f, 0.75f * step);
    for (usize i = 0; i < options_.size(); ++i) {
        const platform::Option& o = options_[i];
        const int index = static_cast<int>(i);
        const bool on = selected_ == index;
        const Rect box{kRowLeft, top + step * static_cast<float>(i), kRowWidth, row_height};
        const float middle = box.y + row_height / 2;
        const Rect left{box.x + 560, box.y, 50, row_height}, right{box.x + 960, box.y, 50, row_height};
        const bool fixed = o.choices.size() == 1;
        canvas.row(box, on);
        canvas.text(o.label, {box.x + 90, box.y - kGap / 2, 450, step}, {.size = letters, .color = on ? kBright : kDim, .spacing = 0.8f, .shorten = true});
        canvas.text(o.choices[o.current].label, {left.x + 50, box.y - kGap / 2, right.x - left.x - 50, step},
                    {.size = letters, .color = on == fixed ? Color{0.58f, 0.80f, 0.92f, 1} : on ? kBright : kDim, .align = Align::Center, .shorten = true});
        spots_.push_back({box, index, std::nullopt});
        if (!on || fixed) continue;
        canvas.arrow(left.x + 25, middle, false, 1);
        canvas.arrow(right.x + 25, middle, true, 1);
        spots_.push_back({left, index, Action::Left});
        spots_.push_back({right, index, Action::Right});
    }
    canvas.text(options_[static_cast<usize>(selected_)].help, {140, 590, 1000, 40},
                {.size = 21, .color = kSoft, .align = Align::Center, .spacing = 0.8f, .shorten = true});
}

void Launcher::draw_progress(Canvas& canvas) {
    const float fraction = installation_->fraction;
    const float middle = 310;
    canvas.magic_circle(kWidth / 2, middle, 430, 0.55f);
    canvas.cloud({kWidth / 2 - 110, middle - 60, 220, 120});
    canvas.progress_ring(kWidth / 2, middle, 456, fraction);
    canvas.text(std::to_string(static_cast<int>(fraction * 100)) + "%", {kWidth / 2 - 150, middle - 50, 300, 100}, {.size = 62, .color = kBright, .align = Align::Center});
    const platform::UpscalerFile* const file = installation_->kind == Work::Download ? platform::file_of(settings_->values().upscaler) : nullptr;
    const bool extracting = installation_->step.load() == install::InstallStep::Extract;
    const std::string step = installation_->cancel ? "Stopping..."
                             : file                ? "Downloading " + std::string(file->label)
                             : extracting          ? "Taking the files out of the dumps"
                                                   : "Compiling the game for this computer";
    canvas.text(step, {140, 556, 1000, 40}, {.size = 26, .color = {0.90f, 0.90f, 1, 1}, .align = Align::Center, .spacing = 1.4f});
    canvas.text(file ? "From " + std::string(file->source) + "." : "The computer can be used meanwhile, a little slower.", {140, 594, 1000, 30}, {.size = 18, .color = kDim, .align = Align::Center, .spacing = 0.6f});
}

void Launcher::draw_message(Canvas& canvas) {
    const Rect box{270, 170, 740, 360};
    canvas.cloud({box.x - 40, box.y - 20, box.w + 80, box.h + 40});
    canvas.text(message_->title, {box.x, box.y + 14, box.w, 50}, {.size = 31, .color = kBright, .align = Align::Center, .spacing = 1.2f, .smallest = 20});
    canvas.text(message_->text, {box.x + 20, box.y + 72, box.w - 40, message_->question ? 170.0f : 260.0f},
                {.size = 22, .color = kSoft, .align = Align::Center, .spacing = 0.4f, .smallest = 11});
    if (!message_->question) return;
    static constexpr const char* kAnswers[] = {"YES", "NO", "LICENSE"};
    for (int i = 0; i < message_->answers(); ++i) {
        const float x = kWidth / 2 + 190 * (static_cast<float>(i) - static_cast<float>(message_->answers() - 1) / 2);
        const bool on = message_->answer == i;
        const Rect answer{x - 90, 436, 180, 56};
        if (on) canvas.row(answer, true);
        canvas.text(kAnswers[i], answer, {.size = 28, .color = on ? kBright : kDim, .align = Align::Center, .spacing = 3});
        spots_.push_back({answer, i, Action::Ok});
    }
}

void Launcher::draw_hints(Canvas& canvas, const Buttons& buttons) {
    struct Hint {
        std::string text;
        std::string button;
        Action action;
    };
    std::vector<Hint> hints;
    if (message_) {
        if (message_->question) hints.push_back({"Back", buttons.back, Action::Back});
        hints.push_back({"OK", buttons.ok, Action::Ok});
    } else if (screen_ == Screen::Menu) {
        if (!in_main_menu()) hints.push_back({"Back", buttons.back, Action::Back});
        hints.push_back({"OK", buttons.ok, Action::Ok});
    } else if (screen_ == Screen::Install) {
        hints = {{"Back", buttons.back, Action::Back}, {selected_ == kSlots ? "Install" : "Choose", buttons.ok, Action::Ok}};
    } else if (screen_ == Screen::Options) {
        hints.push_back({"Back", buttons.back, Action::Back});
        if (options_[static_cast<usize>(selected_)].choices.size() > 1) hints.push_back({"Change", buttons.ok, Action::Ok});
    } else if (screen_ == Screen::Progress && !installation_->cancel) {
        hints = {{"Stop", buttons.back, Action::Back}};
    }
    if (hints.empty()) return;
    const TextStyle style{.size = 21, .color = {0.62f, 0.76f, 0.98f, 1}, .spacing = 0.6f};
    const auto button_width = [&](const Hint& h) { return buttons.gamepad ? 25.0f : canvas.text_width(h.button, {.size = 14}) + 18; };
    float total = 0;
    for (const Hint& h : hints) total += button_width(h) + 8 + canvas.text_width(h.text, style) + 28;
    canvas.hint_band(kWidth - 90 - total - 60);
    float right = kWidth - 90;
    for (const Hint& h : hints) {  // From the right
        const float text = canvas.text_width(h.text, style), button = button_width(h);
        const float left = right - text - 8 - button;
        canvas.text(h.text, {left + button + 8, 638, text + 10, 34}, style);
        if (buttons.gamepad) canvas.round_button(h.button, left + button / 2, 655);
        else canvas.key(h.button, {left, 644, button, 22});
        spots_.push_back({{left - 4, 638, right - left + 8, 34}, -1, h.action});
        right = left - 28;
    }
}

}  // namespace b2::launcher
