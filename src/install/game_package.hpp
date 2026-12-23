#pragma once

#include "install/source.hpp"

#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Reads the game from the user's own dumps: the cartridge (.xci), the update (.nsp) and the keys of their console.
namespace b2::install {

// "name = hexadecimal value" lines. Values are never shown or logged.
class Keys {
public:
    static Keys parse(std::string_view text);
    std::vector<u8> get(const std::string& name, usize size) const;  // Throws when it is missing
    Key128 get128(const std::string& name) const;

private:
    std::map<std::string, std::vector<u8>, std::less<>> values_;
};

struct PackedFile {
    std::string path;  // With '/', always relative and safe to create
    u64 offset = 0;
    u64 size = 0;
};

// The simple containers of the console, PFS0 and HFS0.
std::vector<PackedFile> list_partition(const Source& partition);
std::vector<PackedFile> list_romfs(const Source& romfs);

// The tables that say which parts of a section come from the update (magic "BKTR").
std::vector<PatchRange> read_patch_ranges(const Source& table, u32 entry_count);
std::vector<CtrRange> read_ctr_ranges(const Source& table, u32 entry_count);

struct GamePackage {
    SourcePtr exefs;  // From the update
    SourcePtr romfs;  // The original one with the update applied
};
GamePackage open_game(const std::filesystem::path& xci, const std::filesystem::path& update_nsp, const Keys& keys);

// Writes `files` of `source` below `folder`. `progress` gets the bytes written so far and may be called from any thread.
void extract_files(const Source& source, const std::vector<PackedFile>& files, const std::filesystem::path& folder,
                   const std::function<void(u64)>& progress);

}  // namespace b2::install
