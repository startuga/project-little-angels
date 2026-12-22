#include "common/lz4.hpp"

#include <cstring>

namespace b2 {

bool lz4_decompress_block(std::span<const u8> src,
                          std::vector<u8>& dst,
                          usize expected_size,
                          std::string& error) {
    dst.clear();
    dst.resize(expected_size);

    usize s = 0;
    usize d = 0;

    while (s < src.size()) {
        const u8 token = src[s++];

        // 1. Literal length
        usize lit_len = static_cast<usize>(token >> 4);
        if (lit_len == 15) {
            while (true) {
                if (s >= src.size()) {
                    error = "LZ4 truncated literal length extension";
                    return false;
                }
                const u8 extra = src[s++];
                lit_len += extra;
                if (extra != 255) {
                    break;
                }
            }
        }

        // 2. Copy literals
        if (lit_len > src.size() - s) {
            error = "LZ4 literal length exceeds source buffer";
            return false;
        }
        if (lit_len > expected_size - d) {
            error = "LZ4 literal output overflows expected size";
            return false;
        }
        if (lit_len > 0) {
            std::memcpy(dst.data() + d, src.data() + s, lit_len);
            s += lit_len;
            d += lit_len;
        }

        // Last sequence ends immediately after literals.
        if (s >= src.size()) {
            break;
        }

        // 3. Match offset (little-endian u16)
        if (src.size() - s < 2) {
            error = "LZ4 truncated match offset";
            return false;
        }
        const u16 offset = static_cast<u16>(src[s]) | (static_cast<u16>(src[s + 1]) << 8);
        s += 2;
        if (offset == 0 || offset > d) {
            error = "LZ4 invalid match offset";
            return false;
        }

        // 4. Match length
        usize match_len = static_cast<usize>(token & 0x0F) + 4;
        if ((token & 0x0F) == 15) {
            while (true) {
                if (s >= src.size()) {
                    error = "LZ4 truncated match length extension";
                    return false;
                }
                const u8 extra = src[s++];
                match_len += extra;
                if (extra != 255) {
                    break;
                }
            }
        }

        if (match_len > expected_size - d) {
            error = "LZ4 match output overflows expected size";
            return false;
        }

        // Byte-by-byte copy handles overlapping matches (e.g. offset == 1 RLE).
        usize match_pos = d - offset;
        for (usize i = 0; i < match_len; ++i) {
            dst[d++] = dst[match_pos++];
        }
    }

    if (d != expected_size) {
        error = "LZ4 decompressed size mismatch: got " + std::to_string(d) +
                ", expected " + std::to_string(expected_size);
        return false;
    }

    return true;
}

}  // namespace b2
