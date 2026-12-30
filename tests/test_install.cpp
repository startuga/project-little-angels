#include "install/download.hpp"
#include "install/game_package.hpp"
#include "install/installer.hpp"
#include "platform/upscaler_files.hpp"

#include <process.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>
#include <utility>

// Everything here is made up for the tests: no keys and nothing of the game.
using namespace b2;
using namespace b2::install;
namespace fs = std::filesystem;

namespace {

int g_failures = 0;
#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            std::fprintf(stderr, "FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++g_failures; \
        } \
    } while (0)

std::string error_of(const auto& fn) {
    try {
        fn();
    } catch (const InstallError& e) {
        return e.what();
    }
    return {};
}
bool throws(const auto& fn) { return !error_of(fn).empty(); }

std::vector<u8> hex(std::string_view text) {
    std::vector<u8> out;
    for (usize i = 0; i + 1 < text.size(); i += 2) out.push_back(static_cast<u8>(std::stoi(std::string(text.substr(i, 2)), nullptr, 16)));
    return out;
}

Key128 key(std::string_view text) {
    Key128 k{};
    const std::vector<u8> v = hex(text);
    std::copy_n(v.begin(), k.size(), k.begin());
    return k;
}

template <typename T>
void put(std::vector<u8>& out, T value) {
    const auto* p = reinterpret_cast<const u8*>(&value);
    out.insert(out.end(), p, p + sizeof(T));
}

std::vector<u8> pattern(usize size) {
    std::vector<u8> v(size);
    for (usize i = 0; i < size; ++i) v[i] = static_cast<u8>(i * 7 + (i >> 8) * 13 + (i >> 16));
    return v;
}

// Every read, however it is placed, has to give the same bytes as reading everything at once.
void check_reads(const Source& source, const std::vector<u8>& expected) {
    CHECK(source.size() == expected.size());
    CHECK(source.read_all(0, source.size()) == expected);
    for (const usize size : {usize{1}, usize{15}, usize{16}, usize{17}, usize{512}, usize{700}}) {
        for (usize at = 0; at + size <= expected.size(); at += 1 + size / 3 * 5) {
            CHECK(source.read_all(at, size) == std::vector<u8>(expected.begin() + static_cast<i64>(at), expected.begin() + static_cast<i64>(at + size)));
        }
    }
    CHECK(throws([&] { source.read_all(expected.size(), 1); }));
    CHECK(throws([&] { source.read_all(1, ~u64{0}); }));
}

void test_crypto() {
    const Hash256 abc = sha256(std::vector<u8>{'a', 'b', 'c'});
    CHECK(std::ranges::equal(abc, hex("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad")));

    // NIST SP 800-38A, F.1.1 and F.5.1
    const Key128 k = key("2b7e151628aed2a6abf7158809cf4f3c");
    const std::vector<u8> plain = hex("6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e51");
    std::vector<u8> data = plain;
    aes_ecb_encrypt(k, data);
    CHECK(data == hex("3ad77bb40d7a3660a89ecaf32466ef97f5d3d58503b9699de785895a96fdbaaf"));
    aes_ecb_decrypt(k, data);
    CHECK(data == plain);
    aes_ctr(k, 0xf0f1f2f3f4f5f6f7, 0xf8f9fafbfcfdfeff, data);
    CHECK(data == hex("874d6191b620e3261bef6864990db6ce9806f66b7970fdff8617187bb9fffdff"));

    // IEEE 1619-2007, vector 1
    data = hex("917cf69ebd68b2ec9b9fe9a3eadda692cd43d2f59598ed858c02c2652fbf922e");
    aes_xts_decrypt(Key128{}, Key128{}, 0, 32, data);
    CHECK(data == std::vector<u8>(32));
}

void test_keys() {
    const Keys keys = Keys::parse("\xEF\xBB\xBF" "first = 00112233445566778899aabbccddeeff\r\n; note\r\nkey_one = 000102030405060708090A0b0c0d0e0f\r\nshort=0011\nbad = 0g\nodd = 123\nlast=ffffffffffffffffffffffffffffffff");
    CHECK(keys.get128("first") == key("00112233445566778899aabbccddeeff"));
    CHECK(keys.get128("key_one") == key("000102030405060708090a0b0c0d0e0f"));
    CHECK(keys.get("last", 16) == std::vector<u8>(16, 0xFF));
    for (const char* name : {"short", "bad", "odd", "missing"}) CHECK(throws([&] { keys.get128(name); }));
}

void test_encrypted_ranges() {
    const Key128 k = key("000102030405060708090a0b0c0d0e0f");
    const std::vector<u8> plain = pattern(5000);
    const std::vector<CtrRange> ranges = {{0, 5}, {1024, 9}, {1040, 5}, {4096, 77}};
    constexpr u64 kFileOffset = 0xC000;
    std::vector<u8> encrypted = plain;
    for (usize i = 0; i < ranges.size(); ++i) {
        const usize start = ranges[i].offset, end = i + 1 < ranges.size() ? ranges[i + 1].offset : encrypted.size();
        aes_ctr(k, u64{3} << 32 | ranges[i].generation, (kFileOffset + start) / 16, std::span(encrypted).subspan(start, end - start));
    }
    check_reads(*ctr_source(memory_source(encrypted), k, kFileOffset, 3, ranges), plain);
    CHECK(throws([&] { ctr_source(memory_source(encrypted), k, 0, 3, {{0, 1}, {8, 1}}); }));
    CHECK(throws([&] { ctr_source(memory_source(encrypted), k, 0, 3, {{16, 1}}); }));
}

// A table with more entries than fit in one block
void test_update() {
    constexpr u32 kEntries = 1000, kPerBlock = (0x4000 - 16) / 0x14;
    const std::vector<u8> original = pattern(40000);
    std::vector<u8> update = pattern(40000), expected, table(0x4000);
    for (u8& b : update) b ^= 0xA5;
    const auto poke = [&](usize at, auto value) { std::memcpy(&table[at], &value, sizeof(value)); };
    u64 offset = 0;
    for (u32 i = 0; i < kEntries; ++i) {
        const u32 slot = i % kPerBlock;
        if (slot == 0) table.resize(table.size() + 0x4000);
        const usize block = table.size() - 0x4000;
        const bool from_update = i % 3 == 0;
        const u64 size = 1 + i % 41, source_offset = i * 37 % 39000;
        poke(block + 4, slot + 1);
        poke(block + 16 + slot * 0x14, offset);
        poke(block + 16 + slot * 0x14 + 8, source_offset);
        poke(block + 16 + slot * 0x14 + 16, u32{from_update});
        const auto from = (from_update ? update : original).begin() + static_cast<i64>(source_offset);
        expected.insert(expected.end(), from, from + static_cast<i64>(size));
        offset += size;
    }
    poke(4, u32{2});
    const std::vector<PatchRange> ranges = read_patch_ranges(*memory_source(table), kEntries);
    CHECK(ranges.size() == kEntries);
    check_reads(*patched_source(memory_source(original), memory_source(update), offset, ranges), expected);
    CHECK(throws([&] { read_patch_ranges(*memory_source(table), kEntries * 3); }));
    CHECK(throws([&] { read_patch_ranges(*memory_source({table.begin(), table.begin() + 0x5000}), kEntries); }));
}

void test_damage_is_found() {
    constexpr usize kBlock = 512;
    std::vector<u8> data = pattern(kBlock * 5 + 100);
    for (const bool padded : {false, true}) {
        std::vector<u8> hashes;
        for (usize at = 0; at < data.size(); at += kBlock) {
            std::vector<u8> block(data.begin() + static_cast<i64>(at), data.begin() + static_cast<i64>(std::min(at + kBlock, data.size())));
            if (padded) block.resize(kBlock);
            const Hash256 hash = sha256(block);
            hashes.insert(hashes.end(), hash.begin(), hash.end());
        }
        check_reads(*verified_source(memory_source(data), kBlock, hashes, padded), data);
        std::vector<u8> damaged = data;
        damaged[kBlock * 2 + 5] ^= 1;
        const SourcePtr source = verified_source(memory_source(damaged), kBlock, hashes, padded);
        CHECK(source->read_all(0, kBlock * 2).size() == kBlock * 2);
        CHECK(throws([&] { source->read_all(kBlock * 3 - 1, 1); }));
        CHECK(throws([&] { source->read_all(0, source->size()); }));
        damaged = data;
        damaged.back() ^= 1;
        CHECK(throws([&] { verified_source(memory_source(damaged), kBlock, hashes, padded)->read_all(data.size() - 1, 1); }));
        CHECK(throws([&] { verified_source(memory_source(data), kBlock, {hashes.begin(), hashes.end() - 1}, padded); }));
    }
}

std::vector<u8> partition(const std::vector<std::pair<std::string, std::string>>& files) {
    std::vector<u8> out = {'P', 'F', 'S', '0'};
    std::string names, contents;
    std::vector<u8> entries;
    for (const auto& [name, content] : files) {
        put(entries, u64{contents.size()});
        put(entries, u64{content.size()});
        put(entries, static_cast<u32>(names.size()));
        put(entries, u32{0});
        names += name + '\0';
        contents += content;
    }
    put(out, static_cast<u32>(files.size()));
    put(out, static_cast<u32>(names.size()));
    put(out, u32{0});
    out.insert(out.end(), entries.begin(), entries.end());
    out.insert(out.end(), names.begin(), names.end());
    out.insert(out.end(), contents.begin(), contents.end());
    return out;
}

void test_partition() {
    const SourcePtr source = memory_source(partition({{"main", "abc"}, {"main.npdm", ""}, {"rtld", "defg"}}));
    const std::vector<PackedFile> files = list_partition(*source);
    CHECK(files.size() == 3 && files[0].path == "main" && files[1].size == 0 && files[2].path == "rtld");
    CHECK(source->read_all(files[2].offset, files[2].size) == std::vector<u8>({'d', 'e', 'f', 'g'}));
    for (const char* name : {"..", ".", "", "a/b", "..\\b", "c:", "a ", "a\nb"}) {
        CHECK(throws([&] { list_partition(*memory_source(partition({{name, "x"}}))); }));
    }
    CHECK(throws([&] { list_partition(*memory_source(pattern(64))); }));
}

struct RomfsFolder {
    std::string name;
    u32 sibling, child, file;
};
struct RomfsFile {
    std::string name;
    u32 sibling;
    std::vector<u8> content;
};

std::vector<u8> romfs(const std::vector<RomfsFolder>& folders, const std::vector<RomfsFile>& files) {
    std::vector<u8> dir_table, file_table, data;
    const auto name = [](std::vector<u8>& out, const std::string& n) {
        put(out, u32{0xFFFFFFFF});
        put(out, static_cast<u32>(n.size()));
        out.insert(out.end(), n.begin(), n.end());
        out.resize((out.size() + 3) / 4 * 4);
    };
    for (const RomfsFolder& d : folders) {
        for (const u32 v : {u32{0}, d.sibling, d.child, d.file}) put(dir_table, v);
        name(dir_table, d.name);
    }
    for (const RomfsFile& f : files) {
        put(file_table, u32{0});
        put(file_table, f.sibling);
        put(file_table, u64{data.size()});
        put(file_table, u64{f.content.size()});
        name(file_table, f.name);
        data.insert(data.end(), f.content.begin(), f.content.end());
    }
    std::vector<u8> out;
    const u64 dirs = 0x50, entries = dirs + dir_table.size(), contents = entries + file_table.size();
    for (const u64 v : {u64{0x50}, u64{0}, u64{0}, dirs, u64{dir_table.size()}, u64{0}, u64{0}, entries, u64{file_table.size()}, contents}) put(out, v);
    for (const auto* part : {&dir_table, &file_table, &data}) out.insert(out.end(), part->begin(), part->end());
    return out;
}

void test_romfs() {
    constexpr u32 kNone = 0xFFFFFFFF;
    const std::vector<u8> big = pattern((usize{8} << 20) + 12345);  // More than one piece
    // Folders take 24 bytes and files 32, plus the name rounded up to 4
    const SourcePtr source = memory_source(romfs({{"", kNone, 24, 0}, {"sound", kNone, kNone, 36}},
                                                 {{"a.b", 72, pattern(10)}, {"big", kNone, big}, {"void", kNone, {}}}));
    const std::vector<PackedFile> files = list_romfs(*source);
    CHECK(files.size() == 3);
    const fs::path dir = fs::temp_directory_path() / ("b2_install_test ação " + std::to_string(_getpid()));
    fs::remove_all(dir);
    u64 most = 0;
    std::mutex mutex;
    extract_files(*source, files, dir, [&](u64 done) {
        const std::lock_guard lock(mutex);
        most = std::max(most, done);
    });
    CHECK(most == big.size() + 10);
    CHECK(open_file(dir / "a.b")->read_all(0, 10) == pattern(10));
    CHECK(fs::file_size(dir / "void") == 0);
    CHECK(fs::file_size(dir / "sound" / "big") == big.size() && open_file(dir / "sound" / "big")->read_all(0, big.size()) == big);
    CHECK(throws([&] { extract_files(*source, {{.path = "x", .offset = source->size(), .size = 1}}, dir, [](u64) {}); }));
    fs::remove_all(dir);

    CHECK(throws([&] { list_romfs(*memory_source(romfs({{"", kNone, kNone, 0}}, {{"..", kNone, {}}}))); }));
    CHECK(throws([&] { list_romfs(*memory_source(romfs({{"", kNone, kNone, 0}}, {{"a", 0, {}}}))); }));   // Its own neighbour
    CHECK(throws([&] { list_romfs(*memory_source(romfs({{"", kNone, 0, kNone}}, {{"a", kNone, {}}}))); }));  // Inside itself
    CHECK(throws([&] { list_romfs(*memory_source(romfs({{"", kNone, kNone, 4000}}, {{"a", kNone, {}}}))); }));
}

}  // namespace

void test_destination() {
    const fs::path root = fs::temp_directory_path() / ("b2_destination_test ação " + std::to_string(_getpid()));
    fs::remove_all(root);
    const fs::path installer = root / "installer", other = root / "other";
    fs::create_directories(installer / "engine" / "compiler");
    fs::create_directories(other / "empty");
    CHECK(has_engine(installer));
    CHECK(!has_engine(other));

    // The folder of the installer may be deleted afterwards, so the game never goes there
    CHECK(throws([&] { destination_in(installer, installer); }));
    CHECK(throws([&] { destination_in(installer / "game", installer); }));
    CHECK(throws([&] { destination_in(other / ".." / "INSTALLER" / "x", installer); }));

    // Also when the new folder made for the game would be that one
    const fs::path unpacked = root / "unpacked";
    fs::create_directories(unpacked / "Project Little Angels" / "engine" / "compiler");
    CHECK(throws([&] { destination_in(unpacked, unpacked / "Project Little Angels"); }));
    CHECK(destination_in(unpacked / "game", unpacked / "Project Little Angels") == unpacked / "game");

    CHECK(destination_in(root / "installer 2", installer) == root / "installer 2");
    CHECK(destination_in(other / "empty", installer) == other / "empty");
    CHECK(destination_in((other / "empty").string() + "\\", installer) == other / "empty");
    CHECK(destination_in(other, installer) == other / "Project Little Angels");  // It has something else inside
    std::ofstream(other / kSettingsFile) << "\n";
    CHECK(destination_in(other, installer) == other);  // An earlier installation

    // Nothing is written before the dumps were looked at
    const InstallRequest request{.xci = other / "no.xci", .update = other / "no.nsp", .keys = other / "no.keys", .destination = root / "game"};
    CHECK(throws([&] { install_game(request, installer / kLauncherProgram, {.progress = [](InstallStep, u64, u64) {}, .cancelled = [] { return false; }}); }));
    CHECK(!fs::exists(root / "game"));
    fs::remove_all(root);
}

void test_rebuild() {
    const fs::path root = fs::temp_directory_path() / ("b2_rebuild_test ação " + std::to_string(_getpid()));
    fs::remove_all(root);
    const fs::path games = root / "games", game = games / "Project Little Angels", older = root / "older", moved = root / "moved";
    fs::create_directories(game / "game");
    fs::create_directories(moved);
    CHECK(throws([&] { installed_in(game); }));  // Not extracted until the end
    std::ofstream(game / "game" / "main") << "not a program";
    CHECK(installed_in(game) == game);
    CHECK(installed_in(game.string() + "\\") == game);
    CHECK(installed_in(games) == game);  // What the user chose to install it there
    fs::create_directories(older / "Bayonetta 2" / "game");
    std::ofstream(older / "Bayonetta 2" / "game" / "main") << "not a program";
    CHECK(installed_in(older) == older / "Bayonetta 2");  // The name that the folder had before
    CHECK(throws([&] { installed_in(root); }));
    CHECK(throws([&] { installed_in(root / "nowhere"); }));

    // The settings may say that the files of the game are elsewhere
    std::ofstream(moved / kSettingsFile) << "[game]\nmain = ..\\data\\main\n";
    CHECK(throws([&] { installed_in(moved); }));
    fs::create_directories(root / "data");
    std::ofstream(root / "data" / "main") << "not a program";
    CHECK(installed_in(moved) == moved);

    // When it fails, what is installed stays as it was
    const fs::path installer = root / "installer";
    fs::create_directories(installer / "engine" / "compiler");
    std::ofstream(game / kGameProgram) << "old";
    const auto rebuild = [&] { rebuild_game(game, installer / kLauncherProgram, {.progress = [](InstallStep, u64, u64) {}, .cancelled = [] { return false; }}); };
    CHECK(error_of(rebuild).find("another version") != std::string::npos);
    std::vector<u8> damaged(256);  // It says that it is the right version, and that is all
    std::ranges::copy(hex("f19b2e01e1794f933a9720c1404bb6f6"), damaged.begin() + 0x40);
    std::ofstream(game / "game" / "main", std::ios::binary).write(reinterpret_cast<const char*>(damaged.data()), static_cast<std::streamsize>(damaged.size()));
    CHECK(error_of(rebuild).find("damaged") != std::string::npos);
    CHECK(open_file(game / kGameProgram)->read_all(0, 3) == std::vector<u8>({'o', 'l', 'd'}));
    CHECK(std::distance(fs::directory_iterator(game), {}) == 2);
    fs::remove_all(root);
}

void test_download() {
    const fs::path root = fs::temp_directory_path() / ("b2recomp_download_" + std::to_string(_getpid())), file = root / "new folder" / "library.dll";
    const std::vector<u8> data = {'a', 'b', 'c'};
    const RemoteFile right{.url = "https://localhost/", .size = 3, .sha256 = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"};
    write_checked(right, data, file);
    CHECK(open_file(file)->read_all(0, 3) == data && fs::file_size(file) == 3);

    // Anything else is not kept, and what was there stays
    RemoteFile wrong = right;
    wrong.sha256[63] = 'e';
    CHECK(error_of([&] { write_checked(wrong, data, file); }).find("not the expected file") != std::string::npos);
    wrong = right;
    wrong.size = 4;
    CHECK(throws([&] { write_checked(wrong, data, file); }));
    CHECK(throws([&] { write_checked(right, std::vector<u8>{'a', 'b', 'd'}, file); }));
    CHECK(open_file(file)->read_all(0, 3) == data && std::distance(fs::directory_iterator(file.parent_path()), {}) == 1);

    // Never without encryption
    CHECK(throws([&] { download_file({.url = "http://localhost/", .size = 3, .sha256 = right.sha256}, file, [](u64) {}, [] { return false; }); }));
    fs::remove_all(root);

    for (const platform::UpscalerFile& f : platform::kUpscalerFiles) {
        CHECK(f.url.starts_with("https://raw.githubusercontent.com/") && f.url.ends_with(std::string("/") + f.name) && f.license.starts_with("https://github.com/"));
        CHECK(f.size > 1'000'000 && f.sha256.size() == 64 && f.sha256.find_first_not_of("0123456789abcdef") == std::string_view::npos);
        CHECK(platform::file_of(f.which) == &f);
    }
    CHECK(std::size(platform::kUpscalerFiles) == std::size(platform::kUpscalers) - 1 && platform::file_of(platform::Upscaler::Off) == nullptr);
}

int main() {
    test_crypto();
    test_keys();
    test_encrypted_ranges();
    test_update();
    test_damage_is_found();
    test_partition();
    test_romfs();
    test_destination();
    test_rebuild();
    test_download();
    if (g_failures == 0) std::printf("[b2_install_tests] ALL PASSED!\n");
    return g_failures == 0 ? 0 : 1;
}
