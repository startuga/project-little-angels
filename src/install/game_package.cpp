#include "install/game_package.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <exception>
#include <mutex>
#include <thread>
#include <utility>

namespace b2::install {

namespace {

constexpr u64 kBlock = 0x200;
constexpr usize kNcaHeaderSize = 0xC00;
constexpr u8 kContentProgram = 0;
constexpr usize kExefsSection = 0;
constexpr usize kRomfsSection = 1;

std::string text_at(std::span<const u8> data, usize offset, usize size) {
    if (offset > data.size() || size > data.size() - offset) throw InstallError("The game file is damaged (a name goes past its end).");
    return {reinterpret_cast<const char*>(data.data()) + offset, size};
}

bool has_magic(std::span<const u8> data, usize offset, std::string_view magic) {
    return offset + magic.size() <= data.size() && std::memcmp(data.data() + offset, magic.data(), magic.size()) == 0;
}

template <typename T>
T field(std::span<const u8> data, usize offset) {
    T value{};
    if (!read_le(data, offset, value)) throw InstallError("The game file is damaged (a header is too short).");
    return value;
}

// File names come from the dump, so they must not be able to leave the folder of the game.
void check_name(const std::string& name) {
    const bool bad_character = std::ranges::any_of(name, [](unsigned char c) { return c < 0x20 || std::strchr("/\\:*?\"<>|", c); });
    if (name.empty() || bad_character || name.back() == '.' || name.back() == ' ') {
        throw InstallError("The game file is damaged (it has a file with an impossible name).");
    }
}

const PackedFile* find_file(const std::vector<PackedFile>& files, std::string_view path) {
    const auto it = std::ranges::find(files, path, &PackedFile::path);
    return it == files.end() ? nullptr : &*it;
}

// ---- NCA: one encrypted part of a game ----

struct Nca {
    SourcePtr file;
    std::vector<u8> header;  // Decrypted
    Key128 content_key{};

    u8 content_type() const { return header[0x205]; }
    u64 program_id() const { return field<u64>(header, 0x210); }
    std::span<const u8> section_header(usize index) const { return std::span(header).subspan(0x400 + index * kBlock, kBlock); }
};

std::string key_name(std::string_view prefix, u8 generation) {
    constexpr std::string_view kHex = "0123456789abcdef";
    return std::string(prefix) + "_" + kHex[generation >> 4] + kHex[generation & 15];
}

// The key of an update comes in its ticket, which is encrypted with a key of the console.
Key128 title_key(const Source& package, const std::vector<PackedFile>& files, std::span<const u8> rights_id, u8 generation, const Keys& keys) {
    for (const PackedFile& f : files) {
        if (!f.path.ends_with(".tik") || f.size < 0x2B0) continue;
        const std::vector<u8> ticket = package.read_all(f.offset, f.size);
        if (!std::equal(rights_id.begin(), rights_id.end(), ticket.begin() + 0x2A0)) continue;
        constexpr u32 kRsa2048Sha256 = 0x10004;
        if (field<u32>(ticket, 0) != kRsa2048Sha256 || ticket[0x281] != 0) {
            throw InstallError("The update has a ticket made for one console only, which is not supported.");
        }
        Key128 key{};
        std::copy_n(ticket.begin() + 0x180, key.size(), key.begin());
        aes_ecb_decrypt(keys.get128(key_name("titlekek", generation)), key);
        return key;
    }
    throw InstallError("The update file has no ticket, so it cannot be opened.");
}

std::optional<Nca> open_nca(const Source& package, const std::vector<PackedFile>& files, SourcePtr file, const Keys& keys) {
    if (file->size() < kNcaHeaderSize) return std::nullopt;
    Nca nca{.file = file, .header = file->read_all(0, kNcaHeaderSize), .content_key = {}};
    const std::vector<u8> header_key = keys.get("header_key", 32);
    Key128 data_key{}, tweak_key{};
    std::copy_n(header_key.begin(), 16, data_key.begin());
    std::copy_n(header_key.begin() + 16, 16, tweak_key.begin());
    aes_xts_decrypt(data_key, tweak_key, 0, kBlock, nca.header);
    if (!has_magic(nca.header, 0x200, "NCA3")) {
        throw InstallError("The game could not be opened: \"header_key\" in the keys file is wrong, or the dump is damaged.");
    }
    if (nca.content_type() != kContentProgram) return nca;  // The key is only needed for the program

    const u8 newest = std::max(nca.header[0x206], nca.header[0x220]);
    const u8 generation = newest > 0 ? static_cast<u8>(newest - 1) : u8{0};  // 0 and 1 are the same key
    const std::span<const u8> rights_id = std::span(nca.header).subspan(0x230, 16);
    if (std::ranges::any_of(rights_id, [](u8 b) { return b != 0; })) {
        nca.content_key = title_key(package, files, rights_id, generation, keys);
    } else {
        constexpr usize kCtrKey = 2;
        if (nca.header[0x207] != 0) throw InstallError("This is not a game dump (it uses a system key).");
        std::copy_n(nca.header.begin() + 0x300 + kCtrKey * 16, 16, nca.content_key.begin());
        aes_ecb_decrypt(keys.get128(key_name("key_area_key_application", generation)), nca.content_key);
    }
    return nca;
}

// A decrypted section. `original` is the same section of the unmodified game, for sections that only hold changes.
SourcePtr open_section(const Nca& nca, usize index, const SourcePtr& original) {
    const usize entry = 0x240 + index * 16;
    const u64 start = u64{field<u32>(nca.header, entry)} * kBlock;
    const u64 end = u64{field<u32>(nca.header, entry + 4)} * kBlock;
    if (start == 0 || end <= start) throw InstallError("The game file has no program or no data. Is it the right file?");
    const std::span<const u8> fs = nca.section_header(index);
    const Hash256 hash = sha256(fs);
    if (!std::equal(hash.begin(), hash.end(), nca.header.begin() + 0x280 + static_cast<i64>(index * hash.size()))) {
        throw InstallError("The game file is damaged (the header of a section failed its check).");
    }
    if (field<u32>(fs, 0x148 + 0x10) != 0 || field<u32>(fs, 0x178 + 0x10) != 0) {
        throw InstallError("The game file uses a compressed layout that is not supported.");
    }

    constexpr u8 kAesCtr = 3, kAesCtrEx = 4;
    const u8 encryption = fs[4];
    const SourcePtr raw = slice(nca.file, start, end - start);
    const u32 generation = field<u32>(fs, 0x140), secure_value = field<u32>(fs, 0x144);
    const auto decrypted = [&](std::vector<CtrRange> ranges) {
        return ctr_source(raw, nca.content_key, start, secure_value, std::move(ranges));
    };
    const SourcePtr plain = decrypted({{0, generation}});
    if (encryption == kAesCtr) return plain;
    if (encryption != kAesCtrEx) throw InstallError("The game file uses an encryption that is not supported.");
    if (!original) throw InstallError("The file given as the game is an update. The .xci of the game goes first.");

    // An update: one table gives the counter of each range, the other says where each range comes from
    const auto table = [&](const SourcePtr& from, usize at) {
        if (!has_magic(fs, at + 0x10, "BKTR")) throw InstallError("The update file is damaged (its table of changes is missing).");
        return std::pair{slice(from, field<u64>(fs, at), field<u64>(fs, at + 8)), field<u32>(fs, at + 0x18)};
    };
    const auto [counters, counter_count] = table(plain, 0x120);
    const SourcePtr update = decrypted(read_ctr_ranges(*counters, counter_count));
    const auto [changes, change_count] = table(update, 0x100);
    const u64 total = changes->read_value<u64>(8);
    return patched_source(original, update, total, read_patch_ranges(*changes, change_count));
}

// The files of a section, behind the checks that its header describes.
SourcePtr open_contents(const Nca& nca, usize index, const SourcePtr& section) {
    constexpr usize kHashInfo = 8;
    constexpr u8 kSha256 = 2, kIntegrity = 3;
    const std::span<const u8> fs = nca.section_header(index);
    const auto bytes = [&](usize at) { return std::vector<u8>(fs.begin() + static_cast<i64>(at), fs.begin() + static_cast<i64>(at + 32)); };
    const auto everything = [](const SourcePtr& s) { return s->read_all(0, s->size()); };

    if (fs[3] == kSha256) {  // A table of hashes, checked by the header, and the data
        const u32 block_size = field<u32>(fs, kHashInfo + 0x20);
        const SourcePtr table = slice(section, field<u64>(fs, kHashInfo + 0x28), field<u64>(fs, kHashInfo + 0x30));
        const SourcePtr data = slice(section, field<u64>(fs, kHashInfo + 0x38), field<u64>(fs, kHashInfo + 0x40));
        return verified_source(data, block_size, everything(verified_source(table, std::max<u64>(table->size(), 1), bytes(kHashInfo), false)), false);
    }
    if (fs[3] == kIntegrity && has_magic(fs, kHashInfo, "IVFC")) {  // Each level holds the hashes of the next one
        constexpr usize kLevels = 6;
        std::vector<u8> hashes = bytes(kHashInfo + 0xC0);
        for (usize level = 0;; ++level) {
            const usize at = kHashInfo + 0x10 + level * 0x18;
            const u32 block_bits = field<u32>(fs, at + 16);
            if (block_bits < 9 || block_bits > 24) throw InstallError("The game file is damaged (impossible block size).");
            SourcePtr data = verified_source(slice(section, field<u64>(fs, at), field<u64>(fs, at + 8)), u64{1} << block_bits, std::move(hashes), true);
            if (level + 1 == kLevels) return data;
            hashes = everything(data);
        }
    }
    throw InstallError("The game file uses a layout that is not supported.");
}

Nca find_program(const SourcePtr& package, const Keys& keys, std::optional<u64> program_id, const char* what) {
    const std::vector<PackedFile> files = list_partition(*package);
    std::optional<Nca> best;
    for (const PackedFile& f : files) {
        if (!f.path.ends_with(".nca") || f.path.ends_with(".cnmt.nca")) continue;
        std::optional<Nca> nca = open_nca(*package, files, slice(package, f.offset, f.size), keys);
        if (!nca || nca->content_type() != kContentProgram || (program_id && nca->program_id() != *program_id)) continue;
        if (!best || nca->file->size() > best->file->size()) best = std::move(nca);
    }
    if (!best) throw InstallError(std::string("There is no program for this game in the ") + what + ".");
    return *std::move(best);
}

SourcePtr open_cartridge(const std::filesystem::path& path) {
    const SourcePtr file = open_file(path);
    // Some dumps start with a 0x1000-byte block of cartridge keys
    for (const u64 base : {u64{0}, u64{0x1000}}) {
        if (file->size() < base + 0x200) break;
        const std::vector<u8> header = file->read_all(base, 0x200);
        if (!has_magic(header, 0x100, "HEAD")) continue;
        const SourcePtr card = slice(file, base, file->size() - base);
        const u64 root_offset = field<u64>(header, 0x130);
        const SourcePtr root = slice(card, root_offset, card->size() - std::min(root_offset, card->size()));
        const std::vector<PackedFile> partitions = list_partition(*root);
        const PackedFile* secure = find_file(partitions, "secure");
        if (!secure) break;
        return slice(root, secure->offset, secure->size);
    }
    throw InstallError(path.string() + " is not a cartridge dump (.xci).");
}

// Walks a "BKTR" table: one block that lists the others, and blocks with the entries sorted by offset.
template <typename Fn>
void for_each_table_entry(const Source& table, u32 entry_count, usize entry_size, Fn fn) {
    constexpr u64 kNode = 0x4000;
    constexpr u64 kNodeHeader = 16;
    const u32 blocks = table.read_value<u32>(4);
    const u64 per_block = (kNode - kNodeHeader) / entry_size;
    if (blocks == 0 || blocks > (kNode - kNodeHeader) / 8 || blocks != (entry_count + per_block - 1) / per_block) {
        throw InstallError("The update file is damaged (the size of its table of changes is wrong).");
    }
    for (u32 b = 0; b < blocks; ++b) {
        const std::vector<u8> node = table.read_all(kNode * (1 + b), std::min(kNode, table.size() - std::min(table.size(), kNode * (1 + b))));
        const u32 count = field<u32>(node, 4);
        if (count > per_block) throw InstallError("The update file is damaged (a block of its table of changes is too long).");
        for (u32 i = 0; i < count; ++i) {
            const usize at = kNodeHeader + i * entry_size;
            if (at + entry_size > node.size()) throw InstallError("The update file is damaged (its table of changes ends early).");
            fn(std::span<const u8>(node).subspan(at, entry_size));
        }
    }
}

}  // namespace

Keys Keys::parse(std::string_view text) {
    if (text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);  // Some editors mark their files as UTF-8
    const auto hex = [](char c) {
        return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
    };
    Keys keys;
    while (!text.empty()) {
        const usize end = std::min(text.find('\n'), text.size());
        std::string line(text.substr(0, end));
        text.remove_prefix(std::min(end + 1, text.size()));
        std::erase_if(line, [](unsigned char c) { return std::isspace(c); });
        const usize eq = line.find_first_of("=,");
        if (eq == std::string::npos || (line.size() - eq) % 2 == 0) continue;
        std::vector<u8> value;
        for (usize i = eq + 1; i < line.size(); i += 2) {
            const int high = hex(line[i]), low = hex(line[i + 1]);
            if (high < 0 || low < 0) break;
            value.push_back(static_cast<u8>(high << 4 | low));
        }
        if (value.size() * 2 == line.size() - eq - 1) keys.values_[line.substr(0, eq)] = std::move(value);
    }
    return keys;
}

std::vector<u8> Keys::get(const std::string& name, usize size) const {
    const auto it = values_.find(name);
    if (it == values_.end() || it->second.size() != size) {
        throw InstallError("The keys file has no valid \"" + name + "\". Dump the keys of your console again with its latest system version.");
    }
    return it->second;
}

Key128 Keys::get128(const std::string& name) const {
    const std::vector<u8> value = get(name, 16);
    Key128 key{};
    std::ranges::copy(value, key.begin());
    return key;
}

std::vector<PackedFile> list_partition(const Source& partition) {
    const std::vector<u8> start = partition.read_all(0, 16);
    const bool card = has_magic(start, 0, "HFS0");
    if (!card && !has_magic(start, 0, "PFS0")) throw InstallError("This is not a game package, or the keys do not match it.");
    const u64 entry_size = card ? 0x40 : 0x18;
    const u64 count = field<u32>(start, 4), names_size = field<u32>(start, 8);
    const u64 names = 16 + count * entry_size, data = names + names_size;
    const std::vector<u8> header = partition.read_all(0, data);
    std::vector<PackedFile> files;
    for (u64 i = 0; i < count; ++i) {
        const usize at = static_cast<usize>(16 + i * entry_size);
        const u64 name = names + field<u32>(header, at + 16);
        PackedFile f{.path = name < data ? read_cstr(header, static_cast<usize>(name)) : "", .offset = data + field<u64>(header, at), .size = field<u64>(header, at + 8)};
        check_name(f.path);
        files.push_back(std::move(f));
    }
    return files;
}

std::vector<PackedFile> list_romfs(const Source& romfs) {
    constexpr u32 kNone = 0xFFFFFFFF;
    const std::vector<u8> header = romfs.read_all(0, 0x50);
    if (field<u64>(header, 0) != 0x50) throw InstallError("The data of the game could not be read. The .xci and the update may not match.");
    const std::vector<u8> dirs = romfs.read_all(field<u64>(header, 0x18), field<u64>(header, 0x20));
    const std::vector<u8> entries = romfs.read_all(field<u64>(header, 0x38), field<u64>(header, 0x40));
    const u64 data = field<u64>(header, 0x48);

    std::vector<PackedFile> files;
    std::vector<std::pair<usize, std::string>> pending = {{0, ""}};  // Folders still to visit
    usize visited = 0;
    while (!pending.empty()) {
        const auto [dir, path] = std::move(pending.back());
        pending.pop_back();
        for (usize f = field<u32>(dirs, dir + 12); f != kNone; f = field<u32>(entries, f + 4)) {
            const std::string name = text_at(entries, f + 32, field<u32>(entries, f + 28));
            check_name(name);
            files.push_back({.path = path + name, .offset = data + field<u64>(entries, f + 8), .size = field<u64>(entries, f + 16)});
            if (++visited > entries.size()) throw InstallError("The game file is damaged (its list of files has no end).");
        }
        for (usize d = field<u32>(dirs, dir + 8); d != kNone; d = field<u32>(dirs, d + 4)) {
            const std::string name = text_at(dirs, d + 24, field<u32>(dirs, d + 20));
            check_name(name);
            pending.emplace_back(d, path + name + "/");
            if (++visited > dirs.size() + entries.size()) throw InstallError("The game file is damaged (its list of folders has no end).");
        }
    }
    return files;
}

std::vector<PatchRange> read_patch_ranges(const Source& table, u32 entry_count) {
    std::vector<PatchRange> ranges;
    for_each_table_entry(table, entry_count, 0x14, [&](std::span<const u8> e) {
        ranges.push_back({.offset = field<u64>(e, 0), .source_offset = field<u64>(e, 8), .from_update = field<u32>(e, 16) != 0});
    });
    return ranges;
}

std::vector<CtrRange> read_ctr_ranges(const Source& table, u32 entry_count) {
    std::vector<CtrRange> ranges;
    for_each_table_entry(table, entry_count, 0x10, [&](std::span<const u8> e) {
        ranges.push_back({.offset = field<u64>(e, 0), .generation = field<u32>(e, 12)});
    });
    return ranges;
}

GamePackage open_game(const std::filesystem::path& xci, const std::filesystem::path& update_nsp, const Keys& keys) {
    const Nca game = find_program(open_cartridge(xci), keys, std::nullopt, "cartridge dump");
    const Nca update = find_program(open_file(update_nsp), keys, game.program_id(), "update");
    const SourcePtr original_romfs = open_section(game, kRomfsSection, nullptr);
    return {.exefs = open_contents(update, kExefsSection, open_section(update, kExefsSection, nullptr)),
            .romfs = open_contents(update, kRomfsSection, open_section(update, kRomfsSection, original_romfs))};
}

void extract_files(const Source& source, const std::vector<PackedFile>& files, const std::filesystem::path& folder,
                   const std::function<void(u64)>& progress) {
    struct Output {
        std::once_flag opened;
        HANDLE file = INVALID_HANDLE_VALUE;
        std::atomic<u64> left = 0;
    };
    struct Chunk {
        usize file;
        u64 offset;
    };
    constexpr u64 kChunk = u64{8} << 20;
    std::vector<Output> outputs(files.size());
    std::vector<Chunk> chunks;
    for (usize i = 0; i < files.size(); ++i) {
        const std::filesystem::path target = folder / files[i].path;
        std::filesystem::create_directories(target.parent_path());
        u64 offset = 0;
        do {  // Empty files need one chunk too
            chunks.push_back({i, offset});
            ++outputs[i].left;
        } while ((offset += kChunk) < files[i].size);
    }

    std::atomic<usize> next = 0;
    std::atomic<u64> written = 0;
    std::mutex failure_mutex;
    std::exception_ptr failure;
    const auto fail = [&](const std::filesystem::path& path) {
        const DWORD error = GetLastError();
        throw InstallError("Could not write " + path.string() + (error == ERROR_DISK_FULL ? ": the disk is full." : " (Windows error " + std::to_string(error) + ")."));
    };
    const auto work = [&] {
        try {
            std::vector<u8> buffer;
            for (usize c; (c = next++) < chunks.size();) {
                const PackedFile& f = files[chunks[c].file];
                Output& out = outputs[chunks[c].file];
                const std::filesystem::path target = folder / f.path;
                std::call_once(out.opened, [&] {
                    out.file = CreateFileW(target.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
                    if (out.file == INVALID_HANDLE_VALUE) fail(target);
                });
                buffer.resize(static_cast<usize>(std::min(kChunk, f.size - chunks[c].offset)));
                source.read(f.offset + chunks[c].offset, buffer);
                OVERLAPPED at{};
                at.Offset = static_cast<DWORD>(chunks[c].offset);
                at.OffsetHigh = static_cast<DWORD>(chunks[c].offset >> 32);
                DWORD done = 0;
                if (!buffer.empty() && (!WriteFile(out.file, buffer.data(), static_cast<DWORD>(buffer.size()), &done, &at) || done != buffer.size())) fail(target);
                if (--out.left == 0) CloseHandle(std::exchange(out.file, INVALID_HANDLE_VALUE));
                progress(written += buffer.size());
            }
        } catch (...) {
            next = chunks.size();  // The others stop as well
            const std::lock_guard lock(failure_mutex);
            if (!failure) failure = std::current_exception();
        }
    };
    {
        std::vector<std::jthread> workers;
        for (unsigned i = 0; i < std::clamp(std::thread::hardware_concurrency(), 1u, 8u); ++i) workers.emplace_back(work);
    }
    for (Output& out : outputs) {
        if (out.file != INVALID_HANDLE_VALUE) CloseHandle(out.file);
    }
    if (failure) std::rethrow_exception(failure);
}

}  // namespace b2::install
