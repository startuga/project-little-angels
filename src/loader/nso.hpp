#pragma once

#include "common/types.hpp"

#include <array>
#include <filesystem>
#include <string>
#include <vector>

namespace b2 {

struct NsoSegmentHeader {
    u32 file_offset = 0;
    u32 memory_offset = 0;
    u32 decompressed_size = 0;
};

struct NsoHeader {
    char magic[4]{};
    u32 version = 0;
    u32 reserved = 0;
    u32 flags = 0;
    NsoSegmentHeader text{};
    u32 module_name_offset = 0;
    NsoSegmentHeader rodata{};
    u32 module_name_size = 0;
    NsoSegmentHeader data{};
    u32 bss_size = 0;
    std::array<u8, 32> module_id{};
    u32 text_file_size = 0;
    u32 rodata_file_size = 0;
    u32 data_file_size = 0;
    u32 api_info_offset = 0;
    u32 api_info_size = 0;
    u32 dynstr_offset = 0;
    u32 dynstr_size = 0;
    u32 dynsym_offset = 0;
    u32 dynsym_size = 0;
    std::array<u8, 32> text_hash{};
    std::array<u8, 32> rodata_hash{};
    std::array<u8, 32> data_hash{};

    bool text_compressed() const { return (flags & 0x01u) != 0; }
    bool rodata_compressed() const { return (flags & 0x02u) != 0; }
    bool data_compressed() const { return (flags & 0x04u) != 0; }
};

struct NsoModule {
    std::string filename;
    std::string module_name;
    NsoHeader header{};
    std::vector<u8> image;  // Flat virtual image starting at VA 0x0
    std::vector<std::string> api_info;

    std::string build_id_hex() const;
    std::span<const u8> text_span() const;
    std::span<const u8> rodata_span() const;
    std::span<const u8> data_span() const;
};

bool load_nso_file(const std::filesystem::path& path, NsoModule& out, std::string& error);
bool parse_nso_bytes(std::span<const u8> raw, const std::string& filename, NsoModule& out, std::string& error);

}  // namespace b2
