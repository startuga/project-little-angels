#pragma once

#include <filesystem>

namespace b2::hle {

void fs_set_romfs_root(const std::filesystem::path& path);
void fs_set_savedata_root(const std::filesystem::path& path);

}  // namespace b2::hle
