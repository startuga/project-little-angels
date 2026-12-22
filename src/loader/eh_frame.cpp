#include "loader/eh_frame.hpp"

#include <algorithm>
#include <unordered_map>

namespace b2 {

namespace {

bool read_uleb128(std::span<const u8> data, usize& pos, u64& out) {
    out = 0;
    unsigned shift = 0;
    while (pos < data.size()) {
        const u8 b = data[pos++];
        out |= static_cast<u64>(b & 0x7Fu) << shift;
        if ((b & 0x80u) == 0) {
            return true;
        }
        shift += 7;
        if (shift >= 64) {
            return false;
        }
    }
    return false;
}

bool read_sleb128(std::span<const u8> data, usize& pos, i64& out) {
    out = 0;
    unsigned shift = 0;
    u8 b = 0;
    while (pos < data.size()) {
        b = data[pos++];
        out |= static_cast<i64>(b & 0x7Fu) << shift;
        shift += 7;
        if ((b & 0x80u) == 0) {
            if (shift < 64 && (b & 0x40u) != 0) {
                out |= -(static_cast<i64>(1) << shift);
            }
            return true;
        }
        if (shift >= 64) {
            return false;
        }
    }
    return false;
}

bool read_encoded_ptr(std::span<const u8> img,
                      usize& pos,
                      u8 enc,
                      u64 datarel_base,
                      u64 textrel_base,
                      u64& out,
                      bool apply_base = true) {
    if (enc == 0xFFu) {  // DW_EH_PE_omit
        out = 0;
        return true;
    }

    const u64 pc = static_cast<u64>(pos);
    const u8 fmt = enc & 0x0Fu;
    const u8 app = enc & 0x70u;

    i64 sval = 0;
    u64 uval = 0;
    bool is_signed = false;

    switch (fmt) {
        case 0x00:  // absptr (64-bit on AArch64)
        case 0x04:  // udata8
            if (!read_le(img, pos, uval)) return false;
            pos += 8;
            break;
        case 0x01:  // uleb128
            if (!read_uleb128(img, pos, uval)) return false;
            break;
        case 0x02: {  // udata2
            u16 v = 0;
            if (!read_le(img, pos, v)) return false;
            pos += 2;
            uval = v;
            break;
        }
        case 0x03: {  // udata4
            u32 v = 0;
            if (!read_le(img, pos, v)) return false;
            pos += 4;
            uval = v;
            break;
        }
        case 0x09:  // sleb128
            if (!read_sleb128(img, pos, sval)) return false;
            is_signed = true;
            break;
        case 0x0A: {  // sdata2
            i16 v = 0;
            if (!read_le(img, pos, v)) return false;
            pos += 2;
            sval = v;
            is_signed = true;
            break;
        }
        case 0x0B: {  // sdata4
            i32 v = 0;
            if (!read_le(img, pos, v)) return false;
            pos += 4;
            sval = v;
            is_signed = true;
            break;
        }
        case 0x0C: {  // sdata8
            if (!read_le(img, pos, sval)) return false;
            pos += 8;
            is_signed = true;
            break;
        }
        default:
            return false;
    }

    if (!apply_base) {
        out = is_signed ? static_cast<u64>(sval) : uval;
        return true;
    }

    u64 base = 0;
    switch (app) {
        case 0x00: base = 0; break;              // DW_EH_PE_absptr
        case 0x10: base = pc; break;             // DW_EH_PE_pcrel
        case 0x20: base = textrel_base; break;   // DW_EH_PE_textrel
        case 0x30: base = datarel_base; break;   // DW_EH_PE_datarel
        default:   return false;
    }

    u64 resolved = is_signed ? static_cast<u64>(static_cast<i64>(base) + sval) : (base + uval);
    if ((enc & 0x80u) != 0) {  // DW_EH_PE_indirect
        if (!read_le(img, static_cast<usize>(resolved), resolved)) {
            return false;
        }
    }
    out = resolved;
    return true;
}

struct CieInfo {
    u8 fde_enc = 0x00;
    u8 lsda_enc = 0xFF;
    u64 personality = 0;
    bool has_z_aug = false;
};

bool parse_cie(std::span<const u8> img,
               u64 cie_va,
               u64 datarel_base,
               u64 textrel_base,
               CieInfo& out) {
    out = CieInfo{};
    usize pos = static_cast<usize>(cie_va);
    u32 len32 = 0;
    if (!read_le(img, pos, len32) || len32 == 0) {
        return false;
    }
    pos += 4;
    u64 record_end = pos + len32;
    if (len32 == 0xFFFFFFFFu) {
        u64 len64 = 0;
        if (!read_le(img, pos, len64)) return false;
        pos += 8;
        record_end = pos + len64;
    }
    if (record_end > img.size()) {
        return false;
    }

    u32 cie_id = 0;
    if (!read_le(img, pos, cie_id) || cie_id != 0) {
        return false;
    }
    pos += 4;

    if (pos >= record_end) return false;
    const u8 version = img[pos++];

    std::string aug;
    while (pos < record_end && img[pos] != 0) {
        aug.push_back(static_cast<char>(img[pos++]));
    }
    if (pos >= record_end) return false;
    ++pos;  // NUL terminator

    if (version >= 4) {
        pos += 2;  // address_size + segment_size
    }

    u64 code_align = 0;
    i64 data_align = 0;
    if (!read_uleb128(img, pos, code_align)) return false;
    if (!read_sleb128(img, pos, data_align)) return false;

    if (version == 1) {
        if (pos >= record_end) return false;
        ++pos;  // return_address_register (u8)
    } else {
        u64 ret_reg = 0;
        if (!read_uleb128(img, pos, ret_reg)) return false;
    }

    if (!aug.empty() && aug[0] == 'z') {
        out.has_z_aug = true;
        u64 aug_len = 0;
        if (!read_uleb128(img, pos, aug_len)) return false;
        const usize aug_end = pos + static_cast<usize>(aug_len);
        if (aug_end > record_end) return false;

        for (usize i = 1; i < aug.size(); ++i) {
            switch (aug[i]) {
                case 'R':
                    if (pos >= aug_end) return false;
                    out.fde_enc = img[pos++];
                    break;
                case 'L':
                    if (pos >= aug_end) return false;
                    out.lsda_enc = img[pos++];
                    break;
                case 'P': {
                    if (pos >= aug_end) return false;
                    const u8 p_enc = img[pos++];
                    if (!read_encoded_ptr(img, pos, p_enc, datarel_base, textrel_base, out.personality)) {
                        return false;
                    }
                    break;
                }
                case 'S':
                    break;  // signal frame marker, no data
                default:
                    break;
            }
        }
    }

    return true;
}

}  // namespace

bool parse_eh_frame(const NsoModule& nso, const Mod0Info& mod0, EhFrameInfo& out, std::string& error) {
    out = EhFrameInfo{};
    const std::span<const u8> img = nso.image;

    if (!mod0.found || mod0.eh_frame_hdr_start_va == 0 ||
        mod0.eh_frame_hdr_end_va <= mod0.eh_frame_hdr_start_va ||
        mod0.eh_frame_hdr_end_va > img.size()) {
        error = "No valid .eh_frame_hdr range in MOD0";
        return false;
    }

    const u64 hdr_va = mod0.eh_frame_hdr_start_va;
    const u64 text_va = nso.header.text.memory_offset;
    usize pos = static_cast<usize>(hdr_va);

    if (pos + 4 > img.size()) {
        error = "Truncated .eh_frame_hdr";
        return false;
    }

    const u8 version = img[pos++];
    const u8 eh_frame_ptr_enc = img[pos++];
    const u8 fde_count_enc = img[pos++];
    const u8 table_enc = img[pos++];

    if (version != 1) {
        error = "Unsupported .eh_frame_hdr version: " + std::to_string(version);
        return false;
    }

    if (!read_encoded_ptr(img, pos, eh_frame_ptr_enc, hdr_va, text_va, out.eh_frame_va)) {
        error = "Failed to decode eh_frame_ptr";
        return false;
    }
    if (!read_encoded_ptr(img, pos, fde_count_enc, hdr_va, text_va, out.fde_count, false)) {
        error = "Failed to decode fde_count";
        return false;
    }

    std::unordered_map<u64, CieInfo> cie_cache;

    auto decode_fde_at = [&](u64 fde_va) -> bool {
        usize fpos = static_cast<usize>(fde_va);
        u32 len32 = 0;
        if (!read_le(img, fpos, len32) || len32 == 0) return false;
        fpos += 4;
        u64 record_end = fpos + len32;
        if (len32 == 0xFFFFFFFFu) {
            u64 len64 = 0;
            if (!read_le(img, fpos, len64)) return false;
            fpos += 8;
            record_end = fpos + len64;
        }
        if (record_end > img.size()) return false;

        const u64 cie_ptr_pos = fpos;
        u32 cie_off = 0;
        if (!read_le(img, fpos, cie_off) || cie_off == 0) return false;
        fpos += 4;

        const u64 cie_va = cie_ptr_pos - cie_off;
        auto it = cie_cache.find(cie_va);
        if (it == cie_cache.end()) {
            CieInfo cie{};
            if (!parse_cie(img, cie_va, hdr_va, text_va, cie)) {
                return false;
            }
            it = cie_cache.emplace(cie_va, cie).first;
            ++out.cie_count;
        }
        const CieInfo& cie = it->second;

        u64 pc_begin = 0;
        u64 pc_range = 0;
        if (!read_encoded_ptr(img, fpos, cie.fde_enc, hdr_va, text_va, pc_begin, true)) {
            return false;
        }
        if (!read_encoded_ptr(img, fpos, static_cast<u8>(cie.fde_enc & 0x0Fu), hdr_va, text_va, pc_range, false)) {
            return false;
        }

        bool has_lsda = false;
        if (cie.has_z_aug) {
            u64 aug_len = 0;
            if (read_uleb128(img, fpos, aug_len) && cie.lsda_enc != 0xFFu && aug_len > 0) {
                u64 lsda = 0;
                usize lpos = fpos;
                if (read_encoded_ptr(img, lpos, cie.lsda_enc, hdr_va, text_va, lsda, true) && lsda != 0) {
                    has_lsda = true;
                }
            }
        }

        FunctionRange fr{};
        fr.start = pc_begin;
        fr.end = pc_begin + pc_range;
        fr.personality = cie.personality;
        fr.has_lsda = has_lsda;
        if (fr.personality != 0) ++out.fdes_with_personality;
        if (fr.has_lsda) ++out.fdes_with_lsda;
        out.functions.push_back(fr);
        return true;
    };

    if (table_enc != 0xFFu && out.fde_count > 0) {
        out.functions.reserve(static_cast<usize>(out.fde_count));
        for (u64 i = 0; i < out.fde_count; ++i) {
            u64 init_loc = 0;
            u64 fde_ptr = 0;
            if (!read_encoded_ptr(img, pos, table_enc, hdr_va, text_va, init_loc)) break;
            if (!read_encoded_ptr(img, pos, table_enc, hdr_va, text_va, fde_ptr)) break;
            decode_fde_at(fde_ptr);
        }
    }

    std::sort(out.functions.begin(), out.functions.end(), [](const FunctionRange& a, const FunctionRange& b) {
        return a.start < b.start;
    });

    out.parsed = true;
    return true;
}

}  // namespace b2
