#include "loader/mod0.hpp"

#include <cstring>

namespace b2 {

namespace {

constexpr i64 kDtNull = 0;
constexpr i64 kDtNeeded = 1;
constexpr i64 kDtPltRelSz = 2;
constexpr i64 kDtPltGot = 3;
constexpr i64 kDtHash = 4;
constexpr i64 kDtStrTab = 5;
constexpr i64 kDtSymTab = 6;
constexpr i64 kDtRela = 7;
constexpr i64 kDtRelaSz = 8;
constexpr i64 kDtStrSz = 10;
constexpr i64 kDtSymEnt = 11;
constexpr i64 kDtInit = 12;
constexpr i64 kDtFini = 13;
constexpr i64 kDtSoname = 14;
constexpr i64 kDtJmpRel = 23;
constexpr i64 kDtInitArray = 25;
constexpr i64 kDtFiniArray = 26;
constexpr i64 kDtInitArraySz = 27;
constexpr i64 kDtFiniArraySz = 28;
constexpr i64 kDtGnuHash = 0x6ffffef5;

void parse_rela_table(std::span<const u8> image, u64 va, u64 size_bytes, std::vector<ElfRela>& out) {
    if (va == 0 || size_bytes == 0 || va + size_bytes > image.size()) {
        return;
    }
    const usize count = static_cast<usize>(size_bytes / 24);
    out.reserve(count);
    for (usize i = 0; i < count; ++i) {
        const usize off = static_cast<usize>(va) + i * 24;
        u64 r_offset = 0;
        u64 r_info = 0;
        i64 r_addend = 0;
        read_le(image, off + 0, r_offset);
        read_le(image, off + 8, r_info);
        read_le(image, off + 16, r_addend);
        ElfRela r{};
        r.offset = r_offset;
        r.sym_index = static_cast<u32>(r_info >> 32);
        r.type = static_cast<u32>(r_info & 0xFFFFFFFFu);
        r.addend = r_addend;
        out.push_back(r);
    }
}

void parse_u64_array(std::span<const u8> image, u64 va, u64 size_bytes, std::vector<u64>& out) {
    if (va == 0 || size_bytes == 0 || va + size_bytes > image.size()) {
        return;
    }
    const usize count = static_cast<usize>(size_bytes / 8);
    out.reserve(count);
    for (usize i = 0; i < count; ++i) {
        u64 val = 0;
        read_le(image, static_cast<usize>(va) + i * 8, val);
        out.push_back(val);
    }
}

}  // namespace

const char* aarch64_reloc_name(u32 type) {
    switch (type) {
        case 0:    return "R_AARCH64_NONE";
        case 257:  return "R_AARCH64_ABS64";
        case 258:  return "R_AARCH64_ABS32";
        case 1024: return "R_AARCH64_COPY";
        case 1025: return "R_AARCH64_GLOB_DAT";
        case 1026: return "R_AARCH64_JUMP_SLOT";
        case 1027: return "R_AARCH64_RELATIVE";
        case 1028: return "R_AARCH64_TLS_DTPMOD64";
        case 1029: return "R_AARCH64_TLS_DTPREL64";
        case 1030: return "R_AARCH64_TLS_TPREL64";
        case 1031: return "R_AARCH64_TLSDESC";
        case 1032: return "R_AARCH64_IRELATIVE";
        default:   return "R_AARCH64_UNKNOWN";
    }
}

bool parse_mod0(const NsoModule& nso, Mod0Info& out, std::string& error) {
    out = Mod0Info{};
    const std::span<const u8> img = nso.image;
    const u64 text_base = nso.header.text.memory_offset;

    u32 mod0_rel = 0;
    if (!read_le(img, static_cast<usize>(text_base + 4), mod0_rel)) {
        error = "Image too small to read MOD0 pointer at .text+4";
        return false;
    }

    const u64 mod0_va = text_base + mod0_rel;
    if (mod0_va + 0x1C > img.size() || std::memcmp(img.data() + mod0_va, "MOD0", 4) != 0) {
        error = "MOD0 signature not found at expected offset";
        return false;
    }

    auto read_rel = [&](usize field_off) -> u64 {
        i32 rel = 0;
        read_le(img, static_cast<usize>(mod0_va + field_off), rel);
        return static_cast<u64>(static_cast<i64>(mod0_va) + rel);
    };

    out.found = true;
    out.mod0_va = mod0_va;
    out.dynamic_va = read_rel(0x04);
    out.bss_start_va = read_rel(0x08);
    out.bss_end_va = read_rel(0x0C);
    out.eh_frame_hdr_start_va = read_rel(0x10);
    out.eh_frame_hdr_end_va = read_rel(0x14);
    out.runtime_module_va = read_rel(0x18);

    // Parse .dynamic
    std::vector<u64> needed_offsets;
    u64 soname_off = UINT64_MAX;
    if (out.dynamic_va < img.size()) {
        for (usize pos = static_cast<usize>(out.dynamic_va); pos + 16 <= img.size(); pos += 16) {
            i64 tag = 0;
            u64 val = 0;
            read_le(img, pos, tag);
            read_le(img, pos + 8, val);
            if (tag == kDtNull) {
                break;
            }
            switch (tag) {
                case kDtNeeded:       needed_offsets.push_back(val); break;
                case kDtSoname:       soname_off = val; break;
                case kDtStrTab:       out.strtab_va = val; break;
                case kDtStrSz:        out.strsz = val; break;
                case kDtSymTab:       out.symtab_va = val; break;
                case kDtSymEnt:       out.syment = val; break;
                case kDtRela:         out.rela_va = val; break;
                case kDtRelaSz:       out.relasz = val; break;
                case kDtJmpRel:       out.jmprel_va = val; break;
                case kDtPltRelSz:     out.pltrelsz = val; break;
                case kDtPltGot:       out.pltgot_va = val; break;
                case kDtInit:         out.init_va = val; break;
                case kDtFini:         out.fini_va = val; break;
                case kDtInitArray:    out.init_array_va = val; break;
                case kDtInitArraySz:  out.init_arraysz = val; break;
                case kDtFiniArray:    out.fini_array_va = val; break;
                case kDtFiniArraySz:  out.fini_arraysz = val; break;
                case kDtHash:         out.hash_va = val; break;
                case kDtGnuHash:      out.gnu_hash_va = val; break;
                default: break;
            }
        }
    }

    std::span<const u8> dynstr;
    if (out.strtab_va != 0 && out.strsz != 0 && out.strtab_va + out.strsz <= img.size()) {
        dynstr = img.subspan(static_cast<usize>(out.strtab_va), static_cast<usize>(out.strsz));
    }

    if (soname_off != UINT64_MAX && !dynstr.empty()) {
        out.soname = read_cstr(dynstr, static_cast<usize>(soname_off));
    }
    for (u64 off : needed_offsets) {
        if (!dynstr.empty()) {
            out.needed.push_back(read_cstr(dynstr, static_cast<usize>(off)));
        }
    }

    // Determine symbol table count
    usize sym_count = 0;
    const usize syment = out.syment ? static_cast<usize>(out.syment) : 24;
    if (nso.header.dynsym_size > 0) {
        sym_count = nso.header.dynsym_size / syment;
    } else if (out.hash_va != 0 && out.hash_va + 8 <= img.size()) {
        u32 nchain = 0;
        read_le(img, static_cast<usize>(out.hash_va + 4), nchain);
        sym_count = nchain;
    } else if (out.symtab_va != 0 && out.strtab_va > out.symtab_va) {
        sym_count = static_cast<usize>((out.strtab_va - out.symtab_va) / syment);
    }

    if (out.symtab_va != 0 && sym_count > 0 && out.symtab_va + sym_count * syment <= img.size()) {
        out.symbols.reserve(sym_count);
        for (usize i = 0; i < sym_count; ++i) {
            const usize off = static_cast<usize>(out.symtab_va) + i * syment;
            u32 st_name = 0;
            u8 st_info = 0;
            u8 st_other = 0;
            u16 st_shndx = 0;
            u64 st_value = 0;
            u64 st_size = 0;
            read_le(img, off + 0, st_name);
            read_le(img, off + 4, st_info);
            read_le(img, off + 5, st_other);
            read_le(img, off + 6, st_shndx);
            read_le(img, off + 8, st_value);
            read_le(img, off + 16, st_size);

            ElfSymbol sym{};
            sym.index = static_cast<u32>(i);
            sym.name = dynstr.empty() ? std::string{} : read_cstr(dynstr, st_name);
            sym.value = st_value;
            sym.size = st_size;
            sym.bind = static_cast<u8>(st_info >> 4);
            sym.type = static_cast<u8>(st_info & 0x0Fu);
            sym.other = st_other;
            sym.shndx = st_shndx;
            out.symbols.push_back(std::move(sym));
        }
    }

    parse_rela_table(img, out.rela_va, out.relasz, out.rela_dyn);
    parse_rela_table(img, out.jmprel_va, out.pltrelsz, out.rela_plt);
    parse_u64_array(img, out.init_array_va, out.init_arraysz, out.init_array);
    parse_u64_array(img, out.fini_array_va, out.fini_arraysz, out.fini_array);

    return true;
}

}  // namespace b2
