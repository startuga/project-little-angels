#pragma once

#include "common/types.hpp"
#include "loader/nso.hpp"

#include <string>
#include <vector>

namespace b2 {

struct ElfSymbol {
    u32 index = 0;
    std::string name;
    u64 value = 0;
    u64 size = 0;
    u8 bind = 0;   // STB_LOCAL=0, STB_GLOBAL=1, STB_WEAK=2
    u8 type = 0;   // STT_NOTYPE=0, STT_OBJECT=1, STT_FUNC=2
    u8 other = 0;
    u16 shndx = 0; // SHN_UNDEF=0

    bool is_import() const { return shndx == 0 && !name.empty(); }
    bool is_export() const { return shndx != 0 && (bind == 1 || bind == 2) && !name.empty(); }
    bool is_func() const { return type == 2; }
};

struct ElfRela {
    u64 offset = 0;
    u32 sym_index = 0;
    u32 type = 0;
    i64 addend = 0;
};

struct Mod0Info {
    bool found = false;
    u64 mod0_va = 0;
    u64 dynamic_va = 0;
    u64 bss_start_va = 0;
    u64 bss_end_va = 0;
    u64 eh_frame_hdr_start_va = 0;
    u64 eh_frame_hdr_end_va = 0;
    u64 runtime_module_va = 0;

    std::string soname;
    std::vector<std::string> needed;

    u64 strtab_va = 0;
    u64 strsz = 0;
    u64 symtab_va = 0;
    u64 syment = 24;
    u64 rela_va = 0;
    u64 relasz = 0;
    u64 jmprel_va = 0;
    u64 pltrelsz = 0;
    u64 pltgot_va = 0;
    u64 init_va = 0;
    u64 fini_va = 0;
    u64 init_array_va = 0;
    u64 init_arraysz = 0;
    u64 fini_array_va = 0;
    u64 fini_arraysz = 0;
    u64 hash_va = 0;
    u64 gnu_hash_va = 0;

    std::vector<ElfSymbol> symbols;
    std::vector<ElfRela> rela_dyn;
    std::vector<ElfRela> rela_plt;
    std::vector<u64> init_array;
    std::vector<u64> fini_array;
};

bool parse_mod0(const NsoModule& nso, Mod0Info& out, std::string& error);
const char* aarch64_reloc_name(u32 type);

}  // namespace b2
