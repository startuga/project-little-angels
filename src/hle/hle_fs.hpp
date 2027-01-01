#pragma once

#include <filesystem>

namespace b2::hle {

void fs_set_romfs_root(const std::filesystem::path& path);
void fs_set_savedata_root(const std::filesystem::path& path);
// A copy of the save as the game last left it, in "savedata before cheats" next to it, in a folder with the date as its name. The last ten
// of them stay. False when it could not.
bool fs_copy_savedata();

}  // namespace b2::hle
