#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <type_traits>
#include <vector>

namespace b2 {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using i8 = std::int8_t;
using i16 = std::int16_t;
using i32 = std::int32_t;
using i64 = std::int64_t;
using usize = std::size_t;

template <typename T>
inline bool read_le(std::span<const u8> data, usize offset, T& out) {
    static_assert(std::is_trivially_copyable_v<T>);
    if (offset > data.size() || sizeof(T) > data.size() - offset) {
        return false;
    }
    std::memcpy(&out, data.data() + offset, sizeof(T));
    return true;
}

template <typename T>
inline T read_le_unchecked(const u8* ptr) {
    static_assert(std::is_trivially_copyable_v<T>);
    T val{};
    std::memcpy(&val, ptr, sizeof(T));
    return val;
}

inline std::string read_cstr(std::span<const u8> data, usize offset) {
    if (offset >= data.size()) {
        return {};
    }
    usize end = offset;
    while (end < data.size() && data[end] != 0) {
        ++end;
    }
    return std::string(reinterpret_cast<const char*>(data.data() + offset), end - offset);
}

}  // namespace b2
