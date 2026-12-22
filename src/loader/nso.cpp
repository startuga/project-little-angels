#include "loader/nso.hpp"

#include "common/lz4.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>

namespace b2 {

namespace {

bool load_segment(std::span<const u8> raw,
                  const NsoSegmentHeader& seg,
                  u32 file_size,
                  bool compressed,
                  std::vector<u8>& out_bytes,
                  std::string& error) {
    if (seg.decompressed_size == 0) {
        out_bytes.clear();
        return true;
    }
    const usize src_size = compressed ? static_cast<usize>(file_size) : static_cast<usize>(seg.decompressed_size);
    if (static_cast<usize>(seg.file_offset) > raw.size() ||
        src_size > raw.size() - static_cast<usize>(seg.file_offset)) {
        error = "NSO segment exceeds file bounds";
        return false;
    }

    const auto src = raw.subspan(seg.file_offset, src_size);
    if (compressed) {
        return lz4_decompress_block(src, out_bytes, seg.decompressed_size, error);
    }

    out_bytes.assign(src.begin(), src.end());
    return true;
}

usize align_up(usize val, usize align) {
    return (val + align - 1) & ~(align - 1);
}

}  // namespace

std::string NsoModule::build_id_hex() const {
    // Strip trailing zero bytes commonly padded in 32-byte Build IDs, keeping at least 16 bytes.
    usize len = header.module_id.size();
    while (len > 16 && header.module_id[len - 1] == 0) {
        --len;
    }
    std::string result;
    result.reserve(len * 2);
    static constexpr char kHex[] = "0123456789abcdef";
    for (usize i = 0; i < len; ++i) {
        result.push_back(kHex[(header.module_id[i] >> 4) & 0xFu]);
        result.push_back(kHex[header.module_id[i] & 0xFu]);
    }
    return result;
}

std::span<const u8> NsoModule::text_span() const {
    if (header.text.memory_offset + header.text.decompressed_size > image.size()) {
        return {};
    }
    return std::span<const u8>(image).subspan(header.text.memory_offset, header.text.decompressed_size);
}

std::span<const u8> NsoModule::rodata_span() const {
    if (header.rodata.memory_offset + header.rodata.decompressed_size > image.size()) {
        return {};
    }
    return std::span<const u8>(image).subspan(header.rodata.memory_offset, header.rodata.decompressed_size);
}

std::span<const u8> NsoModule::data_span() const {
    if (header.data.memory_offset + header.data.decompressed_size > image.size()) {
        return {};
    }
    return std::span<const u8>(image).subspan(header.data.memory_offset, header.data.decompressed_size);
}

bool parse_nso_bytes(std::span<const u8> raw, const std::string& filename, NsoModule& out, std::string& error) {
    out = NsoModule{};
    out.filename = filename;

    if (raw.size() < 0x100) {
        error = "File too small for NSO0 header";
        return false;
    }

    auto& h = out.header;
    std::memcpy(h.magic, raw.data(), 4);
    if (std::memcmp(h.magic, "NSO0", 4) != 0) {
        error = "Invalid NSO0 magic";
        return false;
    }

    read_le(raw, 0x04, h.version);
    read_le(raw, 0x08, h.reserved);
    read_le(raw, 0x0C, h.flags);

    read_le(raw, 0x10, h.text.file_offset);
    read_le(raw, 0x14, h.text.memory_offset);
    read_le(raw, 0x18, h.text.decompressed_size);
    read_le(raw, 0x1C, h.module_name_offset);

    read_le(raw, 0x20, h.rodata.file_offset);
    read_le(raw, 0x24, h.rodata.memory_offset);
    read_le(raw, 0x28, h.rodata.decompressed_size);
    read_le(raw, 0x2C, h.module_name_size);

    read_le(raw, 0x30, h.data.file_offset);
    read_le(raw, 0x34, h.data.memory_offset);
    read_le(raw, 0x38, h.data.decompressed_size);
    read_le(raw, 0x3C, h.bss_size);

    std::memcpy(h.module_id.data(), raw.data() + 0x40, 32);

    read_le(raw, 0x60, h.text_file_size);
    read_le(raw, 0x64, h.rodata_file_size);
    read_le(raw, 0x68, h.data_file_size);

    read_le(raw, 0x88, h.api_info_offset);
    read_le(raw, 0x8C, h.api_info_size);
    read_le(raw, 0x90, h.dynstr_offset);
    read_le(raw, 0x94, h.dynstr_size);
    read_le(raw, 0x98, h.dynsym_offset);
    read_le(raw, 0x9C, h.dynsym_size);

    std::memcpy(h.text_hash.data(), raw.data() + 0xA0, 32);
    std::memcpy(h.rodata_hash.data(), raw.data() + 0xC0, 32);
    std::memcpy(h.data_hash.data(), raw.data() + 0xE0, 32);

    if (h.module_name_size > 0 &&
        static_cast<usize>(h.module_name_offset) + h.module_name_size <= raw.size()) {
        out.module_name.assign(reinterpret_cast<const char*>(raw.data() + h.module_name_offset),
                               h.module_name_size);
        while (!out.module_name.empty() && out.module_name.back() == '\0') {
            out.module_name.pop_back();
        }
    }

    std::vector<u8> text_bytes;
    std::vector<u8> rodata_bytes;
    std::vector<u8> data_bytes;

    if (!load_segment(raw, h.text, h.text_file_size, h.text_compressed(), text_bytes, error)) {
        error = ".text: " + error;
        return false;
    }
    if (!load_segment(raw, h.rodata, h.rodata_file_size, h.rodata_compressed(), rodata_bytes, error)) {
        error = ".rodata: " + error;
        return false;
    }
    if (!load_segment(raw, h.data, h.data_file_size, h.data_compressed(), data_bytes, error)) {
        error = ".data: " + error;
        return false;
    }

    const usize text_end = static_cast<usize>(h.text.memory_offset) + h.text.decompressed_size;
    const usize rodata_end = static_cast<usize>(h.rodata.memory_offset) + h.rodata.decompressed_size;
    const usize data_end = static_cast<usize>(h.data.memory_offset) + h.data.decompressed_size + h.bss_size;
    const usize image_size = align_up(std::max({text_end, rodata_end, data_end}), 0x1000);

    out.image.assign(image_size, 0);
    if (!text_bytes.empty()) {
        std::memcpy(out.image.data() + h.text.memory_offset, text_bytes.data(), text_bytes.size());
    }
    if (!rodata_bytes.empty()) {
        std::memcpy(out.image.data() + h.rodata.memory_offset, rodata_bytes.data(), rodata_bytes.size());
    }
    if (!data_bytes.empty()) {
        std::memcpy(out.image.data() + h.data.memory_offset, data_bytes.data(), data_bytes.size());
    }

    // Parse SDK/middleware API info strings located inside .rodata
    if (h.api_info_size > 0 &&
        static_cast<usize>(h.api_info_offset) + h.api_info_size <= rodata_bytes.size()) {
        usize pos = h.api_info_offset;
        const usize end = static_cast<usize>(h.api_info_offset) + h.api_info_size;
        while (pos < end) {
            if (rodata_bytes[pos] == 0) {
                ++pos;
                continue;
            }
            usize str_end = pos;
            while (str_end < end && rodata_bytes[str_end] != 0) {
                ++str_end;
            }
            out.api_info.emplace_back(reinterpret_cast<const char*>(rodata_bytes.data() + pos),
                                      str_end - pos);
            pos = str_end + 1;
        }
    }

    return true;
}

bool load_nso_file(const std::filesystem::path& path, NsoModule& out, std::string& error) {
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs) {
        error = "Failed to open file: " + path.string();
        return false;
    }
    const auto sz = ifs.tellg();
    if (sz < 0) {
        error = "Failed to query file size: " + path.string();
        return false;
    }
    std::vector<u8> raw(static_cast<usize>(sz));
    ifs.seekg(0, std::ios::beg);
    if (!ifs.read(reinterpret_cast<char*>(raw.data()), sz)) {
        error = "Failed to read file: " + path.string();
        return false;
    }
    return parse_nso_bytes(raw, path.filename().string(), out, error);
}

}  // namespace b2
