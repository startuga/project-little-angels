#pragma once

#include "common/types.hpp"
#include "loader/nso.hpp"

#include <filesystem>
#include <functional>

namespace b2::install {

struct BuildOptions {
    std::filesystem::path engine;    // Compiler, headers and libraries that come with the installer
    std::filesystem::path work;      // Emptied first; the caller removes it afterwards
    std::filesystem::path program;   // The .exe to create; its .pdb goes next to it, for the names in crash reports
    unsigned jobs = 0;               // Compilers at the same time; 0 = as many as the processor and the free memory allow
    std::function<bool()> cancelled;  // When it answers yes, everything stops with InstallCancelled
};

// Translates the program of the game to C++, compiles it and links it with our libraries.
// `progress` gets the finished and total steps, always from one thread at a time.
void build_game(const NsoModule& game, const BuildOptions& options, const std::function<void(usize, usize)>& progress);

unsigned default_jobs();

}  // namespace b2::install
