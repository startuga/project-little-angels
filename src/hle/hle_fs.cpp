#include "hle/hle_fs.hpp"
#include "hle/hle_registry.hpp"

#include "runtime/memory.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <io.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace fs = std::filesystem;

namespace b2::hle {

namespace {

using namespace b2::rt;

constexpr u32 kResultSuccess       = 0x00000000u;
constexpr u32 kResultPathNotFound  = 0x00000202u;  // Module 2 (FS), Desc 1
constexpr u32 kResultPathExists    = 0x00000402u;
constexpr u32 kResultIoError       = 0x00000602u;
constexpr u32 kResultTargetLocked  = 0x00000E02u;  // The file is open

std::mutex g_fs_mtx;
fs::path g_romfs_root;
fs::path g_savedata_root = fs::current_path() / "savedata";
std::unordered_map<std::string, fs::path> g_mounts;

struct OpenFileEntry {
    FILE* fp = nullptr;
    fs::path host_path;
    i64 size = 0;
    bool writable = false;
    bool on_staged = false;  // fp already points at the staged copy, open for writing
};

struct DirEntry {
    std::string name;
    bool is_dir = false;
    i64 size = 0;
};

struct OpenDirEntry {
    std::vector<DirEntry> entries;
    std::size_t cursor = 0;
};

std::atomic<u64> g_next_handle{1};
std::unordered_map<u64, OpenFileEntry> g_open_files;
std::unordered_map<u64, OpenDirEntry> g_open_dirs;

// Save data is journaled like on the console: writes go to "<file>.b2new", which replaces the real file only at
// CommitSaveData. A crash or a closed window mid-save leaves the previous save intact.
// A rename stages the file under its new name and keeps the real one, hidden from the game, until the commit.
// The helpers below need g_fs_mtx held.
constexpr const char* kStagedSuffix = ".b2new";
std::set<fs::path> g_staged;        // Files with a staged copy, by their real path
std::set<fs::path> g_renamed_away;  // Real files that the commit removes, or replaces if the name is in use again

fs::path staged_path(const fs::path& host) {
    fs::path p = host;
    p += kStagedSuffix;
    return p;
}

// Where the game's current version of a file is; empty if it was renamed away.
fs::path newest_path(const fs::path& host) {
    if (g_staged.count(host)) return staged_path(host);
    return g_renamed_away.count(host) ? fs::path() : host;
}

void discard_staged() {
    std::error_code ec;
    for (fs::recursive_directory_iterator it(g_savedata_root, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code rm_ec;
        if (it->path().extension() == kStagedSuffix) fs::remove(it->path(), rm_ec);
    }
    g_staged.clear();
    g_renamed_away.clear();
}

// Point a writable handle at the staged copy, creating it on the first write.
bool begin_write(OpenFileEntry& f) {
    if (!f.writable || !f.fp) return false;
    if (f.on_staged) return true;
    const fs::path staged = staged_path(f.host_path);
    if (!g_staged.count(f.host_path)) {
        std::error_code ec;
        fs::copy_file(f.host_path, staged, fs::copy_options::overwrite_existing, ec);
        if (ec) return false;
        g_staged.insert(f.host_path);
    }
    FILE* fp = std::fopen(staged.string().c_str(), "r+b");
    if (!fp) return false;
    std::fclose(f.fp);
    f.fp = fp;
    f.on_staged = true;
    return true;
}

bool commit_staged(const fs::path& host) {
    const fs::path staged = staged_path(host);
    const HANDLE f = CreateFileW(staged.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    FlushFileBuffers(f);  // The new data must be on disk before the rename is
    CloseHandle(f);
    for (int attempt = 0; attempt < 5; ++attempt) {
        if (MoveFileExW(staged.c_str(), host.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
        Sleep(10);  // Antivirus and backup tools hold new files for a moment
    }
    // Something keeps the save open, so it cannot be replaced: overwrite it rather than lose the new one.
    std::error_code ec;
    fs::copy_file(staged, host, fs::copy_options::overwrite_existing, ec);
    if (ec) return false;
    fs::remove(staged, ec);
    return true;
}

bool resolve_guest_path(const std::string& guest_path, fs::path& out_host) {
    const auto colon = guest_path.find(':');
    if (colon == std::string::npos) return false;
    const std::string mount = guest_path.substr(0, colon);
    std::string rel = guest_path.substr(colon + 1);
    while (!rel.empty() && (rel[0] == '/' || rel[0] == '\\')) rel.erase(rel.begin());

    std::lock_guard<std::mutex> lk(g_fs_mtx);
    auto it = g_mounts.find(mount);
    if (it == g_mounts.end() || it->second.empty()) return false;
    // Normalized, because g_staged and g_renamed_away look files up by path
    out_host = (rel.empty() ? it->second : it->second / fs::path(rel)).lexically_normal();
    return true;
}

void hle_fs_query_rom_cache_size(CpuContext& ctx) {
    if (ctx.x[0]) mem_write<u64>(ctx.x[0], 0x10000ULL);
    hle_log("nn::fs", "QueryMountRomCacheSize -> 64 KiB");
    ctx.x[0] = kResultSuccess;
}

void hle_fs_mount_rom(CpuContext& ctx) {
    const std::string name = read_guest_cstr(ctx.x[0]);
    {
        std::lock_guard<std::mutex> lk(g_fs_mtx);
        g_mounts[name] = g_romfs_root;
    }
    hle_log("nn::fs", "MountRom(\"%s\") -> \"%s\"", name.c_str(), g_romfs_root.string().c_str());
    ctx.x[0] = kResultSuccess;
}

void hle_fs_ensure_save(CpuContext& ctx) {
    std::error_code ec;
    fs::create_directories(g_savedata_root, ec);
    hle_log("nn::fs", "EnsureSaveData -> \"%s\"", g_savedata_root.string().c_str());
    ctx.x[0] = kResultSuccess;
}

void hle_fs_mount_save(CpuContext& ctx) {
    const std::string name = read_guest_cstr(ctx.x[0]);
    std::error_code ec;
    fs::create_directories(g_savedata_root, ec);
    {
        std::lock_guard<std::mutex> lk(g_fs_mtx);
        g_mounts[name] = g_savedata_root;
        discard_staged();
    }
    hle_log("nn::fs", "MountSaveData(\"%s\") -> \"%s\"", name.c_str(), g_savedata_root.string().c_str());
    ctx.x[0] = kResultSuccess;
}

void hle_fs_commit_save(CpuContext& ctx) {
    hle_log("nn::fs", "CommitSaveData(\"%s\")", read_guest_cstr(ctx.x[0]).c_str());
    std::lock_guard<std::mutex> lk(g_fs_mtx);
    ctx.x[0] = kResultSuccess;
    // Renamed files stay under their old name until every other file is in place, so none is lost if this stops halfway
    std::vector<fs::path> order(g_staged.begin(), g_staged.end());
    std::stable_partition(order.begin(), order.end(), [](const fs::path& p) { return !g_renamed_away.count(p); });
    std::error_code ec;
    for (const fs::path& host : order) {
        if (ctx.x[0] != kResultSuccess && g_renamed_away.count(host)) return;
        if (!commit_staged(host)) {
            hle_error("nn::fs", "Could not save \"%s\" (Windows error %lu)", host.string().c_str(), GetLastError());
            ctx.x[0] = kResultIoError;
            continue;
        }
        g_renamed_away.erase(host);
        // The staged copy survives if the game still has it open; keep it for the writes that may follow
        if (!fs::exists(staged_path(host), ec)) g_staged.erase(host);
    }
    if (ctx.x[0] != kResultSuccess) return;
    std::erase_if(g_renamed_away, [&](const fs::path& host) {
        fs::remove(host, ec);
        if (!ec) return true;
        hle_error("nn::fs", "Could not remove \"%s\" after its rename (Windows error %d)", host.string().c_str(), ec.value());
        ctx.x[0] = kResultIoError;
        return false;  // Still hidden from the game; the next commit tries again
    });
}

void hle_fs_unmount(CpuContext& ctx) {
    const std::string name = read_guest_cstr(ctx.x[0]);
    std::lock_guard<std::mutex> lk(g_fs_mtx);
    auto it = g_mounts.find(name);
    if (it != g_mounts.end()) {
        if (it->second == g_savedata_root) discard_staged();
        g_mounts.erase(it);
    }
    hle_log("nn::fs", "Unmount(\"%s\")", name.c_str());
}

void hle_fs_get_entry_type(CpuContext& ctx) {
    const u64 out_type_va = ctx.x[0];
    const std::string path = read_guest_cstr(ctx.x[1]);
    fs::path host;
    const bool mounted = resolve_guest_path(path, host);
    if (mounted) {
        std::lock_guard<std::mutex> lk(g_fs_mtx);
        host = newest_path(host);
    }
    if (!mounted || !fs::exists(host)) {
        hle_log("nn::fs", "GetEntryType(\"%s\") -> NOT FOUND", path.c_str());
        ctx.x[0] = kResultPathNotFound;
        return;
    }
    const u32 etype = fs::is_directory(host) ? 0u : 1u;  // 0=Directory, 1=File
    mem_write<u32>(out_type_va, etype);
    ctx.x[0] = kResultSuccess;
}

void hle_fs_open_file(CpuContext& ctx) {
    const u64 out_handle_va = ctx.x[0];
    const std::string path = read_guest_cstr(ctx.x[1]);
    const int mode = static_cast<int>(ctx.x[2]);  // bit0=Read, bit1=Write, bit2=AllowAppend
    fs::path host;
    if (!resolve_guest_path(path, host)) {
        hle_log("nn::fs", "OpenFile(\"%s\", mode=%d) -> UNMOUNTED", path.c_str(), mode);
        ctx.x[0] = kResultPathNotFound;
        return;
    }
    fs::path newest;
    {
        std::lock_guard<std::mutex> lk(g_fs_mtx);
        newest = newest_path(host);
    }
    // Always opened for reading: the first write moves the handle to a staged copy (see begin_write)
    FILE* fp = std::fopen(newest.string().c_str(), "rb");
    if (!fp) {
        hle_log("nn::fs", "OpenFile(\"%s\", mode=%d) -> NOT FOUND (host=\"%s\")",
                path.c_str(), mode, host.string().c_str());
        ctx.x[0] = kResultPathNotFound;
        return;
    }
    _fseeki64(fp, 0, SEEK_END);
    const i64 sz = _ftelli64(fp);
    _fseeki64(fp, 0, SEEK_SET);

    const u64 h = g_next_handle.fetch_add(1);
    {
        std::lock_guard<std::mutex> lk(g_fs_mtx);
        g_open_files[h] = OpenFileEntry{fp, host, sz, (mode & 2) != 0, false};
    }
    mem_write<u64>(out_handle_va, h);
    hle_log("nn::fs", "OpenFile(\"%s\", mode=%d) -> handle=%llu (size=%lld)",
            path.c_str(), mode, static_cast<unsigned long long>(h), static_cast<long long>(sz));
    ctx.x[0] = kResultSuccess;
}

void hle_fs_close_file(CpuContext& ctx) {
    const u64 h = ctx.x[0];
    std::lock_guard<std::mutex> lk(g_fs_mtx);
    auto it = g_open_files.find(h);
    if (it != g_open_files.end()) {
        if (it->second.fp) std::fclose(it->second.fp);
        g_open_files.erase(it);
    }
}

void hle_fs_get_file_size(CpuContext& ctx) {
    const u64 out_sz_va = ctx.x[0];
    const u64 h = ctx.x[1];
    std::lock_guard<std::mutex> lk(g_fs_mtx);
    auto it = g_open_files.find(h);
    if (it == g_open_files.end()) { ctx.x[0] = kResultIoError; return; }
    mem_write<i64>(out_sz_va, it->second.size);
    ctx.x[0] = kResultSuccess;
}

// Overload 1: ReadFile(size_t* out_read, FileHandle handle, i64 offset, void* buf, size_t size)
void hle_fs_read_file_5(CpuContext& ctx) {
    const u64 out_read_va = ctx.x[0];
    const u64 h = ctx.x[1];
    const i64 offset = static_cast<i64>(ctx.x[2]);
    const u64 buf_va = ctx.x[3];
    const std::size_t size = static_cast<std::size_t>(ctx.x[4]);
    std::lock_guard<std::mutex> lk(g_fs_mtx);
    auto it = g_open_files.find(h);
    if (it == g_open_files.end() || !it->second.fp) { ctx.x[0] = kResultIoError; return; }
    _fseeki64(it->second.fp, offset, SEEK_SET);
    const std::size_t n = std::fread(g_mem_base + buf_va, 1, size, it->second.fp);
    if (out_read_va) mem_write<u64>(out_read_va, n);
    ctx.x[0] = kResultSuccess;
}

// Overload 2: ReadFile(FileHandle handle, i64 offset, void* buf, size_t size)
void hle_fs_read_file_4(CpuContext& ctx) {
    const u64 h = ctx.x[0];
    const i64 offset = static_cast<i64>(ctx.x[1]);
    const u64 buf_va = ctx.x[2];
    const std::size_t size = static_cast<std::size_t>(ctx.x[3]);
    std::lock_guard<std::mutex> lk(g_fs_mtx);
    auto it = g_open_files.find(h);
    if (it == g_open_files.end() || !it->second.fp) { ctx.x[0] = kResultIoError; return; }
    _fseeki64(it->second.fp, offset, SEEK_SET);
    (void)std::fread(g_mem_base + buf_va, 1, size, it->second.fp);
    ctx.x[0] = kResultSuccess;
}

void hle_fs_write_file(CpuContext& ctx) {
    const u64 h = ctx.x[0];
    const i64 offset = static_cast<i64>(ctx.x[1]);
    const u64 buf_va = ctx.x[2];
    const std::size_t size = static_cast<std::size_t>(ctx.x[3]);
    std::lock_guard<std::mutex> lk(g_fs_mtx);
    auto it = g_open_files.find(h);
    if (it == g_open_files.end() || !begin_write(it->second)) { ctx.x[0] = kResultIoError; return; }
    _fseeki64(it->second.fp, offset, SEEK_SET);
    const bool written = std::fwrite(g_mem_base + buf_va, 1, size, it->second.fp) == size;
    if (std::fflush(it->second.fp) != 0 || !written) {
        hle_error("nn::fs", "Could not write \"%s\" (disk full?)", it->second.host_path.string().c_str());
        ctx.x[0] = kResultIoError;
        return;
    }
    if (offset + static_cast<i64>(size) > it->second.size) it->second.size = offset + static_cast<i64>(size);
    ctx.x[0] = kResultSuccess;
}

void hle_fs_flush_file(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_fs_mtx);
    auto it = g_open_files.find(ctx.x[0]);
    if (it != g_open_files.end() && it->second.fp) std::fflush(it->second.fp);
    ctx.x[0] = kResultSuccess;
}

void hle_fs_create_file(CpuContext& ctx) {
    const std::string path = read_guest_cstr(ctx.x[0]);
    const i64 size = static_cast<i64>(ctx.x[1]);
    fs::path host;
    if (!resolve_guest_path(path, host)) { ctx.x[0] = kResultPathNotFound; return; }
    std::lock_guard<std::mutex> lk(g_fs_mtx);
    std::error_code ec;
    if (fs::exists(newest_path(host), ec)) { ctx.x[0] = kResultPathExists; return; }
    fs::create_directories(host.parent_path(), ec);
    FILE* fp = std::fopen(staged_path(host).string().c_str(), "wb");
    if (!fp) { ctx.x[0] = kResultIoError; return; }
    if (size > 0) {
        _fseeki64(fp, size - 1, SEEK_SET);
        const u8 z = 0;
        std::fwrite(&z, 1, 1, fp);
    }
    std::fclose(fp);
    g_staged.insert(host);
    ctx.x[0] = kResultSuccess;
}

void hle_fs_delete_file(CpuContext& ctx) {
    fs::path host;
    if (!resolve_guest_path(read_guest_cstr(ctx.x[0]), host)) { ctx.x[0] = kResultPathNotFound; return; }
    std::lock_guard<std::mutex> lk(g_fs_mtx);
    std::error_code ec;
    const bool staged_removed = g_staged.erase(host) != 0 && fs::remove(staged_path(host), ec);
    // The game deletes saves without a commit, so this is immediate. A renamed file is still needed under its old name.
    const bool removed = !g_renamed_away.count(host) && fs::remove(host, ec);
    ctx.x[0] = (removed || staged_removed) ? kResultSuccess : kResultPathNotFound;
}

void hle_fs_rename_file(CpuContext& ctx) {
    fs::path src, dst;
    if (!resolve_guest_path(read_guest_cstr(ctx.x[0]), src) ||
        !resolve_guest_path(read_guest_cstr(ctx.x[1]), dst)) {
        ctx.x[0] = kResultPathNotFound;
        return;
    }
    std::lock_guard<std::mutex> lk(g_fs_mtx);
    std::error_code ec;
    if (!fs::is_regular_file(newest_path(src), ec)) { ctx.x[0] = kResultPathNotFound; return; }
    if (fs::exists(newest_path(dst), ec)) { ctx.x[0] = kResultPathExists; return; }
    for (const auto& [h, f] : g_open_files) {
        if (f.host_path == src) { ctx.x[0] = kResultTargetLocked; return; }
    }
    if (g_staged.count(src)) {
        fs::rename(staged_path(src), staged_path(dst), ec);
    } else {
        fs::copy_file(src, staged_path(dst), fs::copy_options::overwrite_existing, ec);
    }
    if (ec) { ctx.x[0] = kResultIoError; return; }
    g_staged.erase(src);
    g_staged.insert(dst);
    if (fs::exists(src, ec)) g_renamed_away.insert(src);
    ctx.x[0] = kResultSuccess;
}

void hle_fs_set_file_size(CpuContext& ctx) {
    const u64 h = ctx.x[0];
    const i64 sz = static_cast<i64>(ctx.x[1]);
    std::lock_guard<std::mutex> lk(g_fs_mtx);
    auto it = g_open_files.find(h);
    if (it == g_open_files.end() || !begin_write(it->second) || _chsize_s(_fileno(it->second.fp), sz) != 0) {
        ctx.x[0] = kResultIoError;
        return;
    }
    it->second.size = sz;
    ctx.x[0] = kResultSuccess;
}

void hle_fs_create_dir(CpuContext& ctx) {
    fs::path host;
    if (!resolve_guest_path(read_guest_cstr(ctx.x[0]), host)) { ctx.x[0] = kResultPathNotFound; return; }
    std::error_code ec;
    fs::create_directories(host, ec);
    ctx.x[0] = ec ? kResultIoError : kResultSuccess;
}

void hle_fs_delete_dir(CpuContext& ctx) {
    fs::path host;
    if (!resolve_guest_path(read_guest_cstr(ctx.x[0]), host)) { ctx.x[0] = kResultPathNotFound; return; }
    std::error_code ec;
    ctx.x[0] = fs::remove(host, ec) ? kResultSuccess : kResultPathNotFound;
}

void hle_fs_open_dir(CpuContext& ctx) {
    const u64 out_h = ctx.x[0];
    const std::string path = read_guest_cstr(ctx.x[1]);
    fs::path host;
    std::error_code ec;
    if (!resolve_guest_path(path, host) || !fs::is_directory(host, ec)) {
        hle_log("nn::fs", "OpenDirectory(\"%s\") -> NOT FOUND (host=\"%s\")", path.c_str(), host.string().c_str());
        ctx.x[0] = kResultPathNotFound;
        return;
    }
    OpenDirEntry d{};
    std::lock_guard<std::mutex> lk(g_fs_mtx);
    for (fs::directory_iterator it(host, ec), end; !ec && it != end; it.increment(ec)) {
        fs::path real = it->path();
        if (real.extension() == kStagedSuffix) real.replace_extension();
        if (it->path() != newest_path(real)) continue;  // List each file once, as the game last left it
        std::error_code entry_ec;
        const bool is_dir = it->is_directory(entry_ec);
        const auto size = is_dir ? 0 : fs::file_size(it->path(), entry_ec);
        d.entries.push_back({real.filename().string(), is_dir, entry_ec ? 0 : static_cast<i64>(size)});
    }
    const u64 h = g_next_handle.fetch_add(1);
    mem_write<u64>(out_h, h);
    hle_log("nn::fs", "OpenDirectory(\"%s\") -> handle=%llu (%zu entries)",
            path.c_str(), static_cast<unsigned long long>(h), d.entries.size());
    g_open_dirs[h] = std::move(d);
    ctx.x[0] = kResultSuccess;
}

void hle_fs_close_dir(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_fs_mtx);
    g_open_dirs.erase(ctx.x[0]);
}

void hle_fs_get_dir_count(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_fs_mtx);
    auto it = g_open_dirs.find(ctx.x[1]);
    if (it == g_open_dirs.end()) { ctx.x[0] = kResultIoError; return; }
    mem_write<i64>(ctx.x[0], static_cast<i64>(it->second.entries.size()));
    ctx.x[0] = kResultSuccess;
}

void hle_fs_read_dir(CpuContext& ctx) {
    // DirectoryEntry is 0x310 bytes: char name[0x301], pad[3], u8 type(0=dir,1=file), pad[3], i64 fileSize
    const u64 out_cnt_va = ctx.x[0];
    const u64 buf_va = ctx.x[1];
    const u64 h = ctx.x[2];
    const i64 max_cnt = static_cast<i64>(ctx.x[3]);
    std::lock_guard<std::mutex> lk(g_fs_mtx);
    auto it = g_open_dirs.find(h);
    if (it == g_open_dirs.end()) { ctx.x[0] = kResultIoError; return; }
    i64 written = 0;
    while (written < max_cnt && it->second.cursor < it->second.entries.size()) {
        const auto& e = it->second.entries[it->second.cursor++];
        const u64 dst = buf_va + static_cast<u64>(written) * 0x310ULL;
        std::memset(g_mem_base + dst, 0, 0x310);
        std::memcpy(g_mem_base + dst, e.name.c_str(), std::min<std::size_t>(e.name.size(), 0x300));
        mem_write<u8>(dst + 0x304, e.is_dir ? 0u : 1u);
        mem_write<i64>(dst + 0x308, e.size);
        ++written;
    }
    mem_write<i64>(out_cnt_va, written);
    ctx.x[0] = kResultSuccess;
}

}  // namespace

void fs_set_romfs_root(const fs::path& path) {
    std::lock_guard<std::mutex> lk(g_fs_mtx);
    g_romfs_root = path;
}

void fs_set_savedata_root(const fs::path& path) {
    std::lock_guard<std::mutex> lk(g_fs_mtx);
    g_savedata_root = path;
}

bool fs_copy_savedata() {
    constexpr std::size_t kCopiesKept = 10;
    SYSTEMTIME t{};
    GetLocalTime(&t);
    char name[32];
    std::snprintf(name, sizeof(name), "%04u-%02u-%02u %02u.%02u.%02u", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);

    std::lock_guard<std::mutex> lk(g_fs_mtx);  // Never half of what the game commits
    fs::path copies = (g_savedata_root / "").parent_path();
    copies += " before cheats";
    std::error_code ec;
    if (fs::is_empty(g_savedata_root, ec) || ec) return true;  // Nothing was saved yet
    for (fs::recursive_directory_iterator it(g_savedata_root, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file() || it->path().extension() == kStagedSuffix) continue;
        const fs::path to = copies / name / it->path().lexically_relative(g_savedata_root);
        fs::create_directories(to.parent_path(), ec);
        if (!ec) fs::copy_file(it->path(), to, fs::copy_options::overwrite_existing, ec);
        if (ec) break;
    }
    if (ec) {
        hle_error("nn::fs", "Could not copy the save to \"%s\": %s", (copies / name).string().c_str(), ec.message().c_str());
        return false;
    }

    // What else the player may have there is not for this to remove
    const auto shape = [](std::string text) {
        for (char& c : text) c = c >= '0' && c <= '9' ? '0' : c;
        return text;
    };
    std::vector<fs::path> all;
    for (fs::directory_iterator it(copies, ec), end; !ec && it != end; it.increment(ec)) {
        if (shape(it->path().filename().string()) == shape(name)) all.push_back(it->path());
    }
    std::sort(all.begin(), all.end());
    for (std::size_t i = 0; i + kCopiesKept < all.size(); ++i) fs::remove_all(all[i], ec);
    return true;
}

void register_all_fs() {
    register_import("_ZN2nn2fs22QueryMountRomCacheSizeEPm", &hle_fs_query_rom_cache_size);
    register_import("_ZN2nn2fs8MountRomEPKcPvm", &hle_fs_mount_rom);
    register_import("_ZN2nn2fs14EnsureSaveDataERKNS_7account3UidE", &hle_fs_ensure_save);
    register_import("_ZN2nn2fs13MountSaveDataEPKcRKNS_7account3UidE", &hle_fs_mount_save);
    register_import("_ZN2nn2fs14CommitSaveDataEPKc", &hle_fs_commit_save);
    register_import("_ZN2nn2fs7UnmountEPKc", &hle_fs_unmount);
    register_import("_ZN2nn2fs12GetEntryTypeEPNS0_18DirectoryEntryTypeEPKc", &hle_fs_get_entry_type);
    register_import("_ZN2nn2fs8OpenFileEPNS0_10FileHandleEPKci", &hle_fs_open_file);
    register_import("_ZN2nn2fs9CloseFileENS0_10FileHandleE", &hle_fs_close_file);
    register_import("_ZN2nn2fs11GetFileSizeEPlNS0_10FileHandleE", &hle_fs_get_file_size);
    register_import("_ZN2nn2fs8ReadFileEPmNS0_10FileHandleElPvm", &hle_fs_read_file_5);
    register_import("_ZN2nn2fs8ReadFileENS0_10FileHandleElPvm", &hle_fs_read_file_4);
    register_import("_ZN2nn2fs9WriteFileENS0_10FileHandleElPKvmRKNS0_11WriteOptionE", &hle_fs_write_file);
    register_import("_ZN2nn2fs9FlushFileENS0_10FileHandleE", &hle_fs_flush_file);
    register_import("_ZN2nn2fs10CreateFileEPKcl", &hle_fs_create_file);
    register_import("_ZN2nn2fs10DeleteFileEPKc", &hle_fs_delete_file);
    register_import("_ZN2nn2fs10RenameFileEPKcS2_", &hle_fs_rename_file);
    register_import("_ZN2nn2fs11SetFileSizeENS0_10FileHandleEl", &hle_fs_set_file_size);
    register_import("_ZN2nn2fs15CreateDirectoryEPKc", &hle_fs_create_dir);
    register_import("_ZN2nn2fs15DeleteDirectoryEPKc", &hle_fs_delete_dir);
    register_import("_ZN2nn2fs13OpenDirectoryEPNS0_15DirectoryHandleEPKci", &hle_fs_open_dir);
    register_import("_ZN2nn2fs14CloseDirectoryENS0_15DirectoryHandleE", &hle_fs_close_dir);
    register_import("_ZN2nn2fs22GetDirectoryEntryCountEPlNS0_15DirectoryHandleE", &hle_fs_get_dir_count);
    register_import("_ZN2nn2fs13ReadDirectoryEPlPNS0_14DirectoryEntryENS0_15DirectoryHandleEl", &hle_fs_read_dir);
}

}  // namespace b2::hle
