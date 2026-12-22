#include "hle/hle_fs.hpp"
#include "hle/hle_registry.hpp"

#include "runtime/memory.hpp"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace fs = std::filesystem;

namespace b2::hle {

namespace {

using namespace b2::rt;

constexpr u32 kResultSuccess       = 0x00000000u;
constexpr u32 kResultPathNotFound  = 0x00000202u;  // Module 2 (FS), Desc 1
constexpr u32 kResultIoError       = 0x00000602u;

std::mutex g_fs_mtx;
fs::path g_romfs_root;
fs::path g_savedata_root = fs::current_path() / "savedata";
std::unordered_map<std::string, fs::path> g_mounts;

struct OpenFileEntry {
    FILE* fp = nullptr;
    fs::path host_path;
    i64 size = 0;
};

struct OpenDirEntry {
    std::vector<fs::directory_entry> entries;
    std::size_t cursor = 0;
};

std::atomic<u64> g_next_handle{1};
std::unordered_map<u64, OpenFileEntry> g_open_files;
std::unordered_map<u64, OpenDirEntry> g_open_dirs;

bool resolve_guest_path(const std::string& guest_path, fs::path& out_host) {
    const auto colon = guest_path.find(':');
    if (colon == std::string::npos) return false;
    const std::string mount = guest_path.substr(0, colon);
    std::string rel = guest_path.substr(colon + 1);
    while (!rel.empty() && (rel[0] == '/' || rel[0] == '\\')) rel.erase(rel.begin());

    std::lock_guard<std::mutex> lk(g_fs_mtx);
    auto it = g_mounts.find(mount);
    if (it == g_mounts.end() || it->second.empty()) return false;
    out_host = rel.empty() ? it->second : (it->second / fs::path(rel));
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
    }
    hle_log("nn::fs", "MountSaveData(\"%s\") -> \"%s\"", name.c_str(), g_savedata_root.string().c_str());
    ctx.x[0] = kResultSuccess;
}

void hle_fs_commit_save(CpuContext& ctx) {
    hle_log("nn::fs", "CommitSaveData(\"%s\")", read_guest_cstr(ctx.x[0]).c_str());
    ctx.x[0] = kResultSuccess;
}

void hle_fs_unmount(CpuContext& ctx) {
    const std::string name = read_guest_cstr(ctx.x[0]);
    std::lock_guard<std::mutex> lk(g_fs_mtx);
    g_mounts.erase(name);
    hle_log("nn::fs", "Unmount(\"%s\")", name.c_str());
}

void hle_fs_get_entry_type(CpuContext& ctx) {
    const u64 out_type_va = ctx.x[0];
    const std::string path = read_guest_cstr(ctx.x[1]);
    fs::path host;
    if (!resolve_guest_path(path, host) || !fs::exists(host)) {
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
    const char* fmode = (mode & 2) ? ((mode & 1) ? "r+b" : "r+b") : "rb";
    FILE* fp = std::fopen(host.string().c_str(), fmode);
    if (!fp && (mode & 2)) {
        fp = std::fopen(host.string().c_str(), "w+b");
    }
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
        g_open_files[h] = OpenFileEntry{fp, host, sz};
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
    if (it == g_open_files.end() || !it->second.fp) { ctx.x[0] = kResultIoError; return; }
    _fseeki64(it->second.fp, offset, SEEK_SET);
    std::fwrite(g_mem_base + buf_va, 1, size, it->second.fp);
    std::fflush(it->second.fp);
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
    std::error_code ec;
    fs::create_directories(host.parent_path(), ec);
    FILE* fp = std::fopen(host.string().c_str(), "wb");
    if (!fp) { ctx.x[0] = kResultIoError; return; }
    if (size > 0) {
        _fseeki64(fp, size - 1, SEEK_SET);
        const u8 z = 0;
        std::fwrite(&z, 1, 1, fp);
    }
    std::fclose(fp);
    ctx.x[0] = kResultSuccess;
}

void hle_fs_delete_file(CpuContext& ctx) {
    fs::path host;
    if (!resolve_guest_path(read_guest_cstr(ctx.x[0]), host)) { ctx.x[0] = kResultPathNotFound; return; }
    std::error_code ec;
    ctx.x[0] = fs::remove(host, ec) ? kResultSuccess : kResultPathNotFound;
}

void hle_fs_rename_file(CpuContext& ctx) {
    fs::path src, dst;
    if (!resolve_guest_path(read_guest_cstr(ctx.x[0]), src) ||
        !resolve_guest_path(read_guest_cstr(ctx.x[1]), dst)) {
        ctx.x[0] = kResultPathNotFound;
        return;
    }
    std::error_code ec;
    fs::rename(src, dst, ec);
    ctx.x[0] = ec ? kResultIoError : kResultSuccess;
}

void hle_fs_set_file_size(CpuContext& ctx) {
    const u64 h = ctx.x[0];
    const i64 sz = static_cast<i64>(ctx.x[1]);
    std::lock_guard<std::mutex> lk(g_fs_mtx);
    auto it = g_open_files.find(h);
    if (it != g_open_files.end()) it->second.size = sz;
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
    if (!resolve_guest_path(path, host) || !fs::is_directory(host)) {
        hle_log("nn::fs", "OpenDirectory(\"%s\") -> NOT FOUND (host=\"%s\")", path.c_str(), host.string().c_str());
        ctx.x[0] = kResultPathNotFound;
        return;
    }
    OpenDirEntry d{};
    for (const auto& e : fs::directory_iterator(host)) d.entries.push_back(e);
    const u64 h = g_next_handle.fetch_add(1);
    {
        std::lock_guard<std::mutex> lk(g_fs_mtx);
        g_open_dirs[h] = std::move(d);
    }
    mem_write<u64>(out_h, h);
    hle_log("nn::fs", "OpenDirectory(\"%s\") -> handle=%llu (%zu entries)",
            path.c_str(), static_cast<unsigned long long>(h), g_open_dirs[h].entries.size());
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
        const std::string name = e.path().filename().string();
        std::memcpy(g_mem_base + dst, name.c_str(), std::min<std::size_t>(name.size(), 0x300));
        mem_write<u8>(dst + 0x304, e.is_directory() ? 0u : 1u);
        mem_write<i64>(dst + 0x308, e.is_regular_file() ? static_cast<i64>(e.file_size()) : 0);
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
