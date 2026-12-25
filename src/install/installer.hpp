#pragma once

#include "common/types.hpp"
#include "install/source.hpp"

#include <filesystem>
#include <functional>

// Installs the game from the user's own dumps: extracts it, translates its program and compiles it on this computer.
// Nothing of the game comes with the installer, and nothing leaves the computer.
namespace b2::install {

inline constexpr const char* kGameProgram = "b2recomp.exe";
inline constexpr const char* kLauncherProgram = "Project Little Angels.exe";
inline constexpr const char* kSettingsFile = "b2recomp.ini";

struct InstallRequest {
    std::filesystem::path xci;     // Dump of the cartridge
    std::filesystem::path update;  // Dump of the v1.2.0 update (.nsp)
    std::filesystem::path keys;    // prod.keys of the user's console
    std::filesystem::path destination;
    unsigned jobs = 0;             // Compilers at the same time; 0 = decided from the processor and the free memory
};

enum class InstallStep { Extract, Build };

struct InstallEvents {
    std::function<void(InstallStep, u64 done, u64 total)> progress;  // From any thread, one at a time
    std::function<bool()> cancelled;                                 // Asked often, from any thread
};

// Thrown when `cancelled` answered yes
struct InstallCancelled : InstallError {
    InstallCancelled() : InstallError("The installation was cancelled.") {}
};

bool has_engine(const std::filesystem::path& launcher_folder);

// Where the game goes when the user picks `folder`: a new folder inside it when it has other files.
// Throws when that place is not suitable.
std::filesystem::path destination_in(const std::filesystem::path& folder, const std::filesystem::path& launcher_folder);

// The installed game that the user means with `folder`: there, or in the new folder that destination_in made inside it.
// Throws when there is none.
std::filesystem::path installed_in(const std::filesystem::path& folder);

// `launcher` is the program of the launcher, with the "engine" folder next to it. A copy of it goes with the game.
// Throws InstallError with a text for the user. An earlier installation keeps working when this fails.
void install_game(const InstallRequest& request, const std::filesystem::path& launcher, const InstallEvents& events);

// Brings the game installed in `destination` to the version of this launcher. It needs no dumps: the files that were taken
// out of them are still there. Only the steps of InstallStep::Build, and it fails like install_game.
void rebuild_game(const std::filesystem::path& destination, const std::filesystem::path& launcher, const InstallEvents& events);

}  // namespace b2::install
