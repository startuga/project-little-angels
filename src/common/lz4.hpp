#pragma once

#include "common/types.hpp"

#include <span>
#include <string>
#include <vector>

namespace b2 {

// Clean-room LZ4 raw block decompressor (used by Switch NSO0 segments).
bool lz4_decompress_block(std::span<const u8> src,
                          std::vector<u8>& dst,
                          usize expected_size,
                          std::string& error);

}  // namespace b2
