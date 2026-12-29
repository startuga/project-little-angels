#include "install/installer.hpp"

#include "common/cpu.hpp"
#include "install/game_build.hpp"
#include "install/game_package.hpp"
#include "platform/settings.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>

namespace b2::install {

namespace fs = std::filesystem;

namespace {

constexpr const char* kNewFolder = "Project Little Angels";  // Made inside a folder that has other files
constexpr const char* kOldFolder = "Bayonetta 2";            // The same, and the launcher, before they had this name
constexpr const char* kOldLauncher = "b2_launcher.exe";
// The program of v1.2.0, the only one that was tested: the number that is written in it, and the hash of the whole file
constexpr std::array<u8, 16> kBuildId = {0xf1, 0x9b, 0x2e, 0x01, 0xe1, 0x79, 0x4f, 0x93, 0x3a, 0x97, 0x20, 0xc1, 0x40, 0x4b, 0xb6, 0xf6};
constexpr Hash256 kProgramHash = {0x95, 0xb2, 0xd6, 0x54, 0xec, 0x9d, 0x9f, 0xe3, 0x91, 0xf1, 0xa5, 0xad, 0x99, 0x1b, 0xcb, 0x5c,
                                  0x0d, 0x1e, 0xd9, 0x71, 0x05, 0xdc, 0xe4, 0x6e, 0x43, 0x60, 0xdc, 0xe1, 0xd8, 0xa3, 0x35, 0x6e};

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

// The hash comes first, so that nothing is read out of a damaged file
NsoModule read_program(const std::vector<u8>& bytes) {
    if (sha256(bytes) != kProgramHash) {
        constexpr usize kBuildIdAt = 0x40;
        const bool this_version = bytes.size() >= kBuildIdAt + kBuildId.size() && std::equal(kBuildId.begin(), kBuildId.end(), bytes.begin() + kBuildIdAt);
        throw InstallError(this_version ? "The program of the game (\"main\") is damaged or was changed. Install the game again, from dumps that were not changed."
                                        : "This is another version of the game. It has to be the v1.2.0 update (v131072).");
    }
    NsoModule program;
    std::string error;
    if (!parse_nso_bytes(bytes, "main", program, error)) throw InstallError("The program of the game could not be read: " + error);
    return program;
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
    game.program = read_program(game.main_bytes);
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

// The program of the game as it was taken out of the dumps. The user may have put it elsewhere and said so in the settings.
fs::path extracted_program(const fs::path& destination) {
    const platform::SettingsFile settings(destination / kSettingsFile);
    const std::string& written = settings.values().main_file;
    return written.empty() ? destination / "game" / "main" : settings.resolve(written);
}

// Whatever would stop the work after minutes is found out now
void check_before_work(const fs::path& launcher_folder, const fs::path& destination) {
    if (!cpu_has_fma3()) throw InstallError(kNeedsFma3);
    if (!has_engine(launcher_folder)) throw InstallError("The \"engine\" folder is missing. Extract the whole installer first.");
    std::error_code ec;
    for (const fs::path& file : {destination / kGameProgram, destination / kLauncherProgram, destination / kOldLauncher}) {
        if (fs::exists(file, ec) && !std::ofstream(file, std::ios::binary | std::ios::app)) {
            throw InstallError("Could not write " + file.string() + ". Close it first.");
        }
    }
}

// Passes the progress on, from one thread at a time, and stops the work when the user wants to
class Reporter {
public:
    explicit Reporter(const InstallEvents& events) : events_(events) {}
    void operator()(InstallStep step, u64 done, u64 total) {
        if (events_.cancelled()) throw InstallCancelled();
        const std::lock_guard lock(mutex_);
        events_.progress(step, done, total);
    }
    const std::function<bool()>& cancelled() const { return events_.cancelled; }

private:
    const InstallEvents& events_;
    std::mutex mutex_;
};

// Puts the compiled game and a copy of the launcher in `destination`
void build(const NsoModule& game, const fs::path& destination, const fs::path& launcher, unsigned jobs, Reporter& report) {
    const fs::path work = destination / "b2recomp_build_temp";
    need_space(destination, u64{1'500'000'000});
    try {
        const BuildOptions options{.engine = launcher.parent_path() / "engine", .work = work, .program = destination / kGameProgram,
                                   .jobs = jobs, .cancelled = report.cancelled()};
        build_game(game, options, [&](usize done, usize total) { report(InstallStep::Build, done, total); });
    } catch (...) {
        remove_folder(work);
        throw;
    }
    remove_folder(work);
    fs::copy_file(launcher, destination / kLauncherProgram, fs::copy_options::overwrite_existing);
    std::error_code ec;
    fs::remove(destination / kOldLauncher, ec);  // It would stay behind in its old version
}

// Relative paths, so that the whole folder can be moved. What the user changed stays.
void write_settings(const fs::path& destination) {
    platform::SettingsFile settings(destination / kSettingsFile);
    settings.set("game", "main", "game\\main");
    settings.set("game", "romfs", "game\\romfs");
    if (settings.values().save_dir.empty()) settings.set("game", "save", "savedata");
    if (!settings.save()) throw InstallError("Could not write " + settings.path().string() + ".");
}

InstallError could_not_write(const fs::filesystem_error& e) {
    const fs::path& path = e.path2().empty() ? e.path1() : e.path2();  // The second one is where a copy goes
    return InstallError("Could not write " + path.string() + ".\nAnother program may be using it, or the folder may be protected: try another folder.\n\n" +
                        e.code().message());
}

}  // namespace

bool has_engine(const fs::path& launcher_folder) {
    std::error_code ec;
    return fs::is_directory(launcher_folder / "engine" / "compiler", ec);
}

fs::path destination_in(const fs::path& folder, const fs::path& launcher_folder) {
    fs::path destination = fs::absolute(folder).lexically_normal();
    if (!destination.has_filename() && destination != destination.root_path()) destination = destination.parent_path();  // Without a '\' at the end
    std::error_code ec;
    if (fs::exists(destination, ec) && !fs::is_empty(destination, ec) && !fs::exists(destination / kSettingsFile, ec)) {
        destination /= kNewFolder;
    }
    if (has_engine(launcher_folder) && is_inside(destination, launcher_folder)) {
        throw InstallError("The game would go to " + destination.string() + ".\nThat is the folder of the installer, which can be deleted afterwards. Choose another one.");
    }
    return destination;
}

fs::path installed_in(const fs::path& folder) {
    std::error_code ec;
    const fs::path given = fs::absolute(folder).lexically_normal();
    const fs::path chosen = given.has_filename() || given == given.root_path() ? given : given.parent_path();  // Without a '\' at the end
    for (const fs::path& place : {chosen, chosen / kNewFolder, chosen / kOldFolder}) {
        if (fs::is_regular_file(extracted_program(place), ec)) return place;
    }
    throw InstallError("There is no installed game in " + chosen.string() + ".\nIt is the folder that has " + kGameProgram + " and the folder \"game\".");
}

void install_game(const InstallRequest& request, const fs::path& launcher, const InstallEvents& events) try {
    const fs::path& destination = request.destination;
    check_before_work(launcher.parent_path(), destination);
    Reporter report(events);
    report(InstallStep::Extract, 0, 1);
    const OpenedGame game = open_dumps(request);  // Before writing anything
    extract(game, destination / "game", [&](u64 done, u64 total) { report(InstallStep::Extract, done, total); });
    build(game.program, destination, launcher, request.jobs, report);
    write_settings(destination);
} catch (const fs::filesystem_error& e) {
    throw could_not_write(e);
}

void rebuild_game(const fs::path& destination, const fs::path& launcher, const InstallEvents& events) try {
    check_before_work(launcher.parent_path(), destination);
    Reporter report(events);
    report(InstallStep::Build, 0, 1);
    build(read_program(read_file(extracted_program(destination))), destination, launcher, 0, report);
    if (platform::SettingsFile(destination / kSettingsFile).values().main_file.empty()) write_settings(destination);  // The file was deleted
} catch (const fs::filesystem_error& e) {
    throw could_not_write(e);
}

}  // namespace b2::install
