// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace coachman {

using Bytes = std::vector<uint8_t>;

inline void putU16(Bytes &b, uint16_t v)
{
    b.push_back(uint8_t(v >> 8));
    b.push_back(uint8_t(v));
}

inline void putU32(Bytes &b, uint32_t v)
{
    for (int s = 24; s >= 0; s -= 8)
        b.push_back(uint8_t(v >> s));
}

inline void putU64(Bytes &b, uint64_t v)
{
    for (int s = 56; s >= 0; s -= 8)
        b.push_back(uint8_t(v >> s));
}

inline uint16_t getU16(const uint8_t *p)
{
    return uint16_t((uint16_t(p[0]) << 8) | p[1]);
}

inline uint32_t getU32(const uint8_t *p)
{
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
}

inline uint64_t getU64(const uint8_t *p)
{
    return (uint64_t(getU32(p)) << 32) | getU32(p + 4);
}

inline void append(Bytes &dst, const uint8_t *data, size_t size)
{
    dst.insert(dst.end(), data, data + size);
}

inline std::string hexDump(const uint8_t *data, size_t size, size_t max = 48)
{
    static const char digits[] = "0123456789abcdef";
    std::string out;
    const size_t n = size < max ? size : max;
    out.reserve(n * 3 + 4);
    for (size_t i = 0; i < n; ++i) {
        if (i)
            out.push_back(' ');
        out.push_back(digits[data[i] >> 4]);
        out.push_back(digits[data[i] & 0xf]);
    }
    if (size > max)
        out += " …";
    return out;
}

} // namespace coachman
