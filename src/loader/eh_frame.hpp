#pragma once

#include "common/types.hpp"
#include "loader/mod0.hpp"
#include "loader/nso.hpp"

#include <string>
#include <vector>

namespace b2 {

struct FunctionRange {
    u64 start = 0;
    u64 end = 0;
    bool has_lsda = false;
    u64 personality = 0;

    u64 size() const { return end > start ? (end - start) : 0; }
};

struct EhFrameInfo {
    bool parsed = false;
    u64 eh_frame_va = 0;
    u64 fde_count = 0;
    u64 cie_count = 0;
    u64 fdes_with_personality = 0;
    u64 fdes_with_lsda = 0;
    std::vector<FunctionRange> functions;
};

bool parse_eh_frame(const NsoModule& nso, const Mod0Info& mod0, EhFrameInfo& out, std::string& error);

}  // namespace b2
