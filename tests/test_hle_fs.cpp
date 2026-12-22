#include "hle/hle_fs.hpp"
#include "hle/hle_registry.hpp"
#include "runtime/memory.hpp"

#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using b2::rt::CpuContext;
using b2::rt::u32;
using b2::rt::u64;

namespace {

int g_failures = 0;

void expect(bool ok, const char* what) {
    if (ok) return;
    std::cerr << "[FAIL] " << what << "\n";
    ++g_failures;
}

constexpr u32 kPathNotFound = 0x202, kPathExists = 0x402;
constexpr u64 kName = 0x1000, kName2 = 0x1400, kOut = 0x1800, kBuf = 0x2000;

std::vector<b2::rt::u8> g_mem(0x10000);

u64 guest_str(u64 va, const std::string& s) {
    std::memcpy(g_mem.data() + va, s.c_str(), s.size() + 1);
    return va;
}

u32 call(const char* symbol, std::initializer_list<u64> args) {
    CpuContext ctx{};
    std::size_t i = 0;
    for (u64 a : args) ctx.x[i++] = a;
    b2::hle::find_import(symbol)(ctx);
    return static_cast<u32>(ctx.x[0]);
}

void mount() { call("_ZN2nn2fs13MountSaveDataEPKcRKNS_7account3UidE", {guest_str(kName, "SAVE")}); }
u32 commit() { return call("_ZN2nn2fs14CommitSaveDataEPKc", {guest_str(kName, "SAVE")}); }
u32 create(const std::string& path, u64 size) { return call("_ZN2nn2fs10CreateFileEPKcl", {guest_str(kName, path), size}); }
void close(u64 h) { call("_ZN2nn2fs9CloseFileENS0_10FileHandleE", {h}); }

u32 open(const std::string& path, u64 mode, u64& h) {
    const u32 r = call("_ZN2nn2fs8OpenFileEPNS0_10FileHandleEPKci", {kOut, guest_str(kName, path), mode});
    h = b2::rt::mem_read<u64>(kOut);
    return r;
}

u32 write(u64 h, u64 offset, const std::string& data) {
    std::memcpy(g_mem.data() + kBuf, data.data(), data.size());
    return call("_ZN2nn2fs9WriteFileENS0_10FileHandleElPKvmRKNS0_11WriteOptionE", {h, offset, kBuf, data.size()});
}

std::string guest_read(const std::string& path) {
    u64 h = 0;
    if (open(path, 1, h) != 0) return "<missing>";
    call("_ZN2nn2fs8ReadFileEPmNS0_10FileHandleElPvm", {kOut, h, 0, kBuf, 64});
    close(h);
    return std::string(reinterpret_cast<const char*>(g_mem.data() + kBuf), b2::rt::mem_read<u64>(kOut));
}

std::string disk_read(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), {});
}

std::size_t files_in(const fs::path& dir) {
    return static_cast<std::size_t>(std::distance(fs::directory_iterator(dir), fs::directory_iterator()));
}

void test_save_journal(const fs::path& dir) {
    const fs::path save = dir / "save.sav";
    std::ofstream(save, std::ios::binary) << "old-save";
    mount();

    // The disk keeps the previous save until the commit, but the game already sees what it wrote
    u64 h = 0;
    expect(open("SAVE:/save.sav", 2, h) == 0 && write(h, 0, "NEW") == 0, "Write to an existing save");
    close(h);
    expect(disk_read(save) == "old-save", "Uncommitted write leaves the real save intact");
    expect(guest_read("SAVE:/save.sav") == "NEW-save", "The game reads its uncommitted write");
    expect(commit() == 0 && disk_read(save) == "NEW-save", "Commit replaces the save");
    expect(files_in(dir) == 1, "Commit leaves no staged file");

    // The process dies between the write and the commit: the next start finds the previous save
    open("SAVE:/save.sav", 2, h);
    write(h, 0, "BAD");
    close(h);
    mount();
    expect(guest_read("SAVE:/save.sav") == "NEW-save" && files_in(dir) == 1, "An interrupted save is discarded");

    // Opened for reading and writing but only read
    expect(open("SAVE:/save.sav", 3, h) == 0, "Open for reading and writing");
    close(h);
    expect(files_in(dir) == 1, "Opening alone stages nothing");
}

void test_new_and_resized_files(const fs::path& dir) {
    u64 h = 0;
    mount();
    expect(open("SAVE:/none.sav", 3, h) == kPathNotFound && !fs::exists(dir / "none.sav"), "Opening a missing save does not create it");
    expect(create("SAVE:/slot.sav", 8) == 0 && create("SAVE:/slot.sav", 8) == kPathExists, "Create once");
    expect(open("SAVE:/slot.sav", 2, h) == 0 && write(h, 0, "12345678") == 0, "Write to a new save");
    expect(call("_ZN2nn2fs11SetFileSizeENS0_10FileHandleEl", {h, 5}) == 0, "Shrink");
    close(h);
    expect(!fs::exists(dir / "slot.sav"), "A new save appears only at the commit");
    expect(commit() == 0 && disk_read(dir / "slot.sav") == "12345", "Commit creates the save with its final size");

    expect(open("SAVE:/slot.sav", 1, h) == 0 && write(h, 0, "x") != 0, "Read-only handles reject writes");
    close(h);
    expect(call("_ZN2nn2fs10RenameFileEPKcS2_", {guest_str(kName, "SAVE:/slot.sav"), guest_str(kName2, "SAVE:/two.sav")}) == 0 &&
           guest_read("SAVE:/two.sav") == "12345", "Rename");
    expect(call("_ZN2nn2fs10DeleteFileEPKc", {guest_str(kName, "SAVE:/two.sav")}) == 0 && !fs::exists(dir / "two.sav"), "Delete");
}

void test_commit_before_close(const fs::path& dir) {
    u64 h = 0;
    mount();
    open("SAVE:/save.sav", 2, h);
    write(h, 0, "ONE");
    expect(commit() == 0 && disk_read(dir / "save.sav") == "ONE-save", "Commit with the file still open");
    write(h, 0, "TWO");
    close(h);
    expect(commit() == 0 && disk_read(dir / "save.sav") == "TWO-save", "Writes after that commit reach the next one");
    expect(files_in(dir) == 1, "No staged file is left behind");
}

void test_commit_while_save_is_open_elsewhere(const fs::path& dir) {
    const fs::path save = dir / "save.sav";
    mount();
    std::ifstream held(save, std::ios::binary);  // Blocks replacing the file, as a backup tool would
    u64 h = 0;
    open("SAVE:/save.sav", 2, h);
    write(h, 0, "HELD");
    close(h);
    expect(commit() == 0 && disk_read(save) == "HELDsave", "Commit still saves when the file cannot be replaced");
}

}  // namespace

int main() {
    const fs::path dir = fs::temp_directory_path() / "b2_fs_tests";
    fs::remove_all(dir);
    fs::create_directories(dir);
    b2::hle::g_trace_hle = false;
    b2::rt::mem_attach_external(g_mem.data(), g_mem.size(), 0);
    b2::hle::register_all_fs();
    b2::hle::fs_set_savedata_root(dir);

    test_save_journal(dir);
    test_new_and_resized_files(dir);
    test_commit_before_close(dir);
    test_commit_while_save_is_open_elsewhere(dir);

    fs::remove_all(dir);
    if (g_failures == 0) {
        std::cout << "[PASS] All b2_fs_tests passed.\n";
        return 0;
    }
    std::cerr << "[FAIL] " << g_failures << " test(s) failed.\n";
    return 1;
}
