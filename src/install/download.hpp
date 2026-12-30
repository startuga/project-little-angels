#pragma once

#include "install/installer.hpp"

#include <filesystem>
#include <functional>
#include <span>
#include <string>

namespace b2::install {

struct RemoteFile {
    std::string url;  // https
    u64 size = 0;
    std::string sha256;  // 64 small letters and digits
};

// Downloads a file, and writes it only when it is exactly the expected one. What was there before stays when this fails.
// Throws InstallError with a text for the user, or InstallCancelled.
void download_file(const RemoteFile& file, const std::filesystem::path& destination, const std::function<void(u64 done)>& progress,
                   const std::function<bool()>& cancelled);

// The last part of it
void write_checked(const RemoteFile& file, std::span<const u8> data, const std::filesystem::path& destination);

// Whether this PC has the Microsoft Visual C++ Redistributable (x64), as new as the files that are downloaded need it
bool has_visual_cpp();

}  // namespace b2::install
