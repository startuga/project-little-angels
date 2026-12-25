#pragma once

#include <filesystem>
#include <string>

namespace b2::launcher {

std::filesystem::path desktop_folder();  // Empty when Windows does not tell

// The shortcut in `folder` that opens `program`, whatever its name is. Empty when there is none.
std::filesystem::path find_shortcut(const std::filesystem::path& folder, const std::filesystem::path& program);

// Makes one with this name, or with a number behind it when something else has the name. Empty when Windows did not allow it.
std::filesystem::path create_shortcut(const std::filesystem::path& folder, const std::filesystem::path& program, const std::wstring& name);

}  // namespace b2::launcher
