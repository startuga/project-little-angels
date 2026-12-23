#include "install/installer.hpp"

#include "common/cpu.hpp"
#include "install/game_build.hpp"
#include "install/game_package.hpp"
#include "platform/settings.hpp"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>

namespace b2::install {

namespace fs = std::filesystem;

namespace {

constexpr const char* kBuildId = "f19b2e01e1794f933a9720c1404bb6f6";  // Program of v1.2.0, the only one that was tested

std::vector<u8> read_file(const fs::path& path) {
    const SourcePtr file = open_file(path);
    return file->read_all(0, file->size());
}

void need_space(const fs::path& folder, u64 bytes) {
    std::error_code ec;
    const fs::space_info space = fs::space(folder, ec);
    if (!ec && space.available < bytes) {
        const auto gb = [](u64 b) { return std::to_string((b + 999'999'999) / 1'000'000'000) + " GB"; };
        throw InstallError("Not enough space in " + folder.string() + ": it needs " + gb(bytes) + " and has " + gb(space.available) + ".");
    }
}

struct OpenedGame {
    GamePackage package;
    PackedFile main;
    std::vector<u8> main_bytes;
    NsoModule program;
};

OpenedGame open_dumps(const InstallRequest& request) {
    std::ifstream in(request.keys, std::ios::binary);
    if (!in) throw InstallError("Could not open " + request.keys.string() + ".");
    const Keys keys = Keys::parse(std::string(std::istreambuf_iterator<char>(in), {}));
    OpenedGame game{.package = open_game(request.xci, request.update, keys), .main = {}, .main_bytes = {}, .program = {}};
    const std::vector<PackedFile> exefs = list_partition(*game.package.exefs);
    const auto main = std::ranges::find(exefs, "main", &PackedFile::path);
    if (main == exefs.end()) throw InstallError("The update has no program.");
    game.main = *main;
    game.main_bytes = game.package.exefs->read_all(main->offset, main->size);
    std::string error;
    if (!parse_nso_bytes(game.main_bytes, "main", game.program, error)) throw InstallError("The program of the game could not be read: " + error);
    if (game.program.build_id_hex() != kBuildId) {
        throw InstallError("This is another version of the game. It has to be the v1.2.0 update (v131072).");
    }
    return game;
}

// The compilers that were just stopped and antivirus programs hold files a little longer
void remove_folder(const fs::path& folder) {
    std::error_code ec;
    for (int i = 0; i < 20; ++i) {
        fs::remove_all(folder, ec);
        if (!fs::exists(folder, ec)) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
}

void extract(const OpenedGame& game, const fs::path& folder, const std::function<void(u64, u64)>& progress) {
    const fs::path main = folder / "main", romfs = folder / "romfs";
    const std::vector<PackedFile> data = list_romfs(*game.package.romfs);
    // "main" is written last, so with it in place the rest is complete
    std::error_code ec;
    const auto same_size = [&](const PackedFile& f) { return fs::file_size(romfs / f.path, ec) == f.size && !ec; };
    if (fs::exists(main, ec) && std::all_of(data.begin(), data.end(), same_size) && read_file(main) == game.main_bytes) return;

    fs::remove(main);
    u64 total = 0;
    for (const PackedFile& f : data) total += f.size;
    fs::create_directories(folder);
    need_space(folder, total);
    try {
        extract_files(*game.package.romfs, data, romfs, [&](u64 done) { progress(done, total); });
    } catch (...) {
        remove_folder(romfs);  // Gigabytes that nobody could use
        throw;
    }
    extract_files(*game.package.exefs, {game.main}, folder, [](u64) {});
}

bool is_inside(const fs::path& path, const fs::path& folder) {
    std::error_code ec;
    const fs::path inner = fs::weakly_canonical(path, ec), outer = fs::weakly_canonical(folder, ec);
    const fs::path relative = inner.lexically_relative(outer);
    return !relative.empty() && *relative.begin() != "..";
}

}  // namespace

bool has_engine(const fs::path& launcher_folder) {
    std::error_code ec;
    return fs::is_directory(launcher_folder / "engine" / "compiler", ec);
}

fs::path destination_in(const fs::path& folder, const fs::path& launcher_folder) {
    fs::path destination = fs::absolute(folder).lexically_normal();
    if (!destination.has_filename() && destination != destination.root_path()) destination = destination.parent_path();  // Without a '\' at the end
    if (has_engine(launcher_folder) && is_inside(destination, launcher_folder)) {
        throw InstallError("The folder of the installer can be deleted afterwards, so the game has to go somewhere else.");
    }
    std::error_code ec;
    if (fs::exists(destination, ec) && !fs::is_empty(destination, ec) && !fs::exists(destination / kSettingsFile, ec)) {
        destination /= "Bayonetta 2";  // Never mixed with other files
    }
    return destination;
}

void install_game(const InstallRequest& request, const fs::path& launcher, const InstallEvents& events) try {
    const fs::path launcher_folder = launcher.parent_path();
    if (!cpu_has_fma3()) throw InstallError(kNeedsFma3);
    if (!has_engine(launcher_folder)) throw InstallError("The \"engine\" folder is missing. Extract the whole installer first.");
    const fs::path& destination = request.destination;
    const fs::path program = destination / kGameProgram;
    std::error_code ec;
    for (const fs::path& file : {program, destination / kLauncherProgram}) {  // Found out now and not after minutes of work
        if (fs::exists(file, ec) && !std::ofstream(file, std::ios::binary | std::ios::app)) {
            throw InstallError("Could not write " + file.string() + ". Close it first.");
        }
    }

    std::mutex mutex;
    const auto report = [&](InstallStep step, u64 done, u64 total) {
        if (events.cancelled()) throw InstallCancelled();
        const std::lock_guard lock(mutex);
        events.progress(step, done, total);
    };
    report(InstallStep::Extract, 0, 1);
    const OpenedGame game = open_dumps(request);  // Before writing anything
    extract(game, destination / "game", [&](u64 done, u64 total) { report(InstallStep::Extract, done, total); });

    const fs::path work = destination / "b2recomp_build_temp";
    need_space(destination, u64{1'500'000'000});
    try {
        build_game(game.program, {.engine = launcher_folder / "engine", .work = work, .program = program, .jobs = request.jobs, .cancelled = events.cancelled},
                   [&](usize done, usize total) { report(InstallStep::Build, done, total); });
    } catch (...) {
        remove_folder(work);
        throw;
    }
    remove_folder(work);
    fs::copy_file(launcher, destination / kLauncherProgram, fs::copy_options::overwrite_existing);

    // Relative paths, so that the whole folder can be moved. What the user changed stays.
    platform::SettingsFile settings(destination / kSettingsFile);
    settings.set("game", "main", "game\\main");
    settings.set("game", "romfs", "game\\romfs");
    if (settings.values().save_dir.empty()) settings.set("game", "save", "savedata");
    if (!settings.save()) throw InstallError("Could not write " + settings.path().string() + ".");
} catch (const fs::filesystem_error& e) {
    const fs::path& path = e.path2().empty() ? e.path1() : e.path2();  // The second one is where a copy goes
    throw InstallError("Could not write " + path.string() + ".\nAnother program may be using it, or the folder may be protected: try another folder.\n\n" +
                       e.code().message());
}

}  // namespace b2::install
