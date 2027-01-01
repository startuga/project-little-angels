#include "hle/hle_fs.hpp"
#include "hle/hle_registry.hpp"
#include "runtime/memory.hpp"

#include <process.h>

#include <algorithm>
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

constexpr u32 kPathNotFound = 0x202, kPathExists = 0x402, kTargetLocked = 0xE02;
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

u32 rename(const std::string& from, const std::string& to) {
    return call("_ZN2nn2fs10RenameFileEPKcS2_", {guest_str(kName, from), guest_str(kName2, to)});
}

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
    expect(guest_read("SAVE:/./save.sav") == "NEW-save" && guest_read("SAVE:/sub/..//save.sav") == "NEW-save", "Any spelling of the path finds it");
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
    expect(rename("SAVE:/slot.sav", "SAVE:/two.sav") == 0 && guest_read("SAVE:/two.sav") == "12345", "Rename");
    expect(commit() == 0 && disk_read(dir / "two.sav") == "12345" && !fs::exists(dir / "slot.sav"), "Commit applies the rename");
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

// A rename is part of the journal too: losing power before the commit must not lose the save
void test_rename_is_journaled(const fs::path& dir) {
    const std::string saved = disk_read(dir / "save.sav");
    u64 h = 0;
    mount();
    open("SAVE:/save.sav", 2, h);
    expect(rename("SAVE:/save.sav", "SAVE:/moved.sav") == kTargetLocked, "An open file cannot be renamed");
    write(h, 0, "NEXT");
    close(h);
    expect(rename("SAVE:/save.sav", "SAVE:/moved.sav") == 0, "Rename a save with uncommitted writes");
    expect(guest_read("SAVE:/save.sav") == "<missing>" && guest_read("SAVE:/moved.sav") == "NEXT" + saved.substr(4), "The game sees the rename at once");
    expect(rename("SAVE:/save.sav", "SAVE:/other.sav") == kPathNotFound &&
           call("_ZN2nn2fs12GetEntryTypeEPNS0_18DirectoryEntryTypeEPKc", {kOut, guest_str(kName, "SAVE:/save.sav")}) == kPathNotFound, "The old name is gone");
    mount();
    expect(guest_read("SAVE:/save.sav") == saved && files_in(dir) == 1, "An uncommitted rename is undone");

    expect(create("SAVE:/busy.sav", 4) == 0 && rename("SAVE:/save.sav", "SAVE:/busy.sav") == kPathExists, "Rename does not overwrite another file");
    expect(rename("SAVE:/save.sav", "SAVE:/moved.sav") == 0 && create("SAVE:/save.sav", 2) == 0, "The old name can be used again");
    expect(commit() == 0 && disk_read(dir / "moved.sav") == saved && fs::file_size(dir / "save.sav") == 2, "Commit keeps both files");
    for (const char* name : {"busy.sav", "moved.sav", "save.sav"}) fs::remove(dir / name);
}

// Another program keeps the old name open: the commit cannot finish, and the game must not see that file come back
void test_renamed_file_is_open_elsewhere(const fs::path& dir) {
    std::ofstream(dir / "old.sav", std::ios::binary) << "data";
    mount();
    expect(rename("SAVE:/old.sav", "SAVE:/new.sav") == 0, "Rename a committed save");
    {
        std::ifstream held(dir / "old.sav", std::ios::binary);
        expect(commit() != 0, "Commit reports that the old name is still there");
        expect(disk_read(dir / "new.sav") == "data", "The new name is saved all the same");
        expect(guest_read("SAVE:/old.sav") == "<missing>", "The old name stays hidden from the game");
    }
    expect(commit() == 0 && !fs::exists(dir / "old.sav") && guest_read("SAVE:/new.sav") == "data", "The next commit removes the old name");
    fs::remove(dir / "old.sav");
    fs::remove(dir / "new.sav");
}

void test_subfolders_and_listing(const fs::path& dir) {
    mount();
    expect(create("SAVE:/sub/slot.sav", 4) == 0, "Create in a subfolder");
    mount();
    expect(fs::is_empty(dir / "sub"), "An interrupted save in a subfolder is discarded");
    fs::remove_all(dir / "sub");

    std::ofstream(dir / "list.sav", std::ios::binary) << "small";
    u64 h = 0;
    open("SAVE:/list.sav", 6, h);
    write(h, 0, "much larger");
    constexpr u64 kEntries = 0x4000;
    expect(call("_ZN2nn2fs13OpenDirectoryEPNS0_15DirectoryHandleEPKci", {kOut, guest_str(kName, "SAVE:/"), 3}) == 0, "Open the save folder");
    const u64 d = b2::rt::mem_read<u64>(kOut);
    call("_ZN2nn2fs13ReadDirectoryEPlPNS0_14DirectoryEntryENS0_15DirectoryHandleEl", {kOut, kEntries, d, 4});
    expect(b2::rt::mem_read<u64>(kOut) == 1 && b2::hle::read_guest_cstr(kEntries) == "list.sav", "A file being written is listed once");
    expect(b2::rt::mem_read<u64>(kEntries + 0x308) == 11, "The listing shows the size the game wrote");
    close(h);
    mount();
    fs::remove(dir / "list.sav");
}

// "saves" in Japanese: not representable in the usual Windows code pages
void test_copy_of_the_save(const fs::path& dir) {
    const fs::path saves = dir / "savedata", copies = dir / "savedata before cheats";
    fs::create_directories(saves / "sub");
    b2::hle::fs_set_savedata_root(saves);
    mount();
    expect(create("SAVE:/a.sav", 1) == 0 && create("SAVE:/sub/b.sav", 1) == 0, "Two saves");
    u64 h = 0;
    open("SAVE:/a.sav", 6, h);
    write(h, 0, "first");
    close(h);
    commit();
    open("SAVE:/a.sav", 6, h);
    write(h, 0, "later");  // It is not committed, so it may be half of something
    close(h);

    // Eleven older ones, and a folder of the player that is not one of these
    for (int day = 10; day <= 20; ++day) fs::create_directories(copies / ("2026-01-" + std::to_string(day) + " 10.00.00"));
    fs::create_directories(copies / "2026 my old save 00");  // As long as their names
    expect(b2::hle::fs_copy_savedata(), "Copy the save");
    expect(!fs::exists(copies / "2026-01-11 10.00.00") && fs::exists(copies / "2026-01-12 10.00.00"), "Only the last copies stay");
    expect(fs::exists(copies / "2026 my old save 00") && files_in(copies) == 11, "What else is there stays");
    fs::path last;
    for (const auto& e : fs::directory_iterator(copies)) {
        if (e.path().filename() != "2026 my old save 00") last = std::max(last, e.path());
    }
    expect(disk_read(last / "a.sav") == "first" && fs::exists(last / "sub" / "b.sav") && files_in(last) == 2, "The copy has what was committed");
    expect(commit() == 0 && disk_read(saves / "a.sav") == "later", "The save goes on after the copy");

    b2::hle::fs_set_savedata_root(dir / "none");
    expect(b2::hle::fs_copy_savedata() && !fs::exists(dir / "none before cheats"), "There is nothing to copy before the first save");
    b2::hle::fs_set_savedata_root(dir);
}

void test_folder_outside_the_code_page(const fs::path& dir) {
    const fs::path japanese = dir / L"\u30bb\u30fc\u30d6";
    fs::create_directories(japanese);
    b2::hle::fs_set_savedata_root(japanese);
    try {
        mount();
        expect(create("SAVE:/save.sav", 4) == 0 && commit() == 0 && fs::file_size(japanese / "save.sav") == 4, "Save inside a folder with a Japanese name");
    } catch (const std::exception& e) {
        expect(false, e.what());
    }
    b2::hle::fs_set_savedata_root(dir);
}

}  // namespace

int main() {
    // One folder per run, since both builds may be tested at once
    const fs::path dir = fs::temp_directory_path() / ("b2_fs_tests_" + std::to_string(_getpid()));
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
    test_rename_is_journaled(dir);
    test_renamed_file_is_open_elsewhere(dir);
    test_subfolders_and_listing(dir);
    test_copy_of_the_save(dir);
    test_folder_outside_the_code_page(dir);

    fs::remove_all(dir);
    if (g_failures == 0) {
        std::cout << "[PASS] All b2_fs_tests passed.\n";
        return 0;
    }
    std::cerr << "[FAIL] " << g_failures << " test(s) failed.\n";
    return 1;
}
