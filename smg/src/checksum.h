// SPDX-License-Identifier: GPL-3.0-or-later
// CRC-32 (ISO 3309, as in PNG and zlib) and Adler-32 (RFC 1950).
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace smg::checksum {

// Eight tables to take eight bytes a step ("slicing by 8"), made at compile time.
struct CrcTables {
    uint32_t t[8][256];
    constexpr CrcTables() : t{} {
        for (uint32_t n = 0; n < 256; n++) {
            uint32_t c = n;
            for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[0][n] = c;
        }
        for (int k = 1; k < 8; k++)
            for (uint32_t n = 0; n < 256; n++) t[k][n] = t[0][t[k - 1][n] & 0xff] ^ (t[k - 1][n] >> 8);
    }
};
inline constexpr CrcTables kCrc;

inline uint32_t crc32(uint32_t crc, const uint8_t* p, size_t n) {
    const auto& t = kCrc.t;
    uint32_t c = ~crc;
    for (; n >= 8; p += 8, n -= 8) {
        uint64_t w;
        std::memcpy(&w, p, 8);   // little-endian
        w ^= c;
        c = t[7][w & 0xff] ^ t[6][(w >> 8) & 0xff] ^ t[5][(w >> 16) & 0xff] ^ t[4][(w >> 24) & 0xff] ^
            t[3][(w >> 32) & 0xff] ^ t[2][(w >> 40) & 0xff] ^ t[1][(w >> 48) & 0xff] ^ t[0][w >> 56];
    }
    for (; n; p++, n--) c = t[0][(c ^ *p) & 0xff] ^ (c >> 8);
    return ~c;
}

inline uint32_t adler32(uint32_t adler, const uint8_t* p, size_t n) {
    constexpr uint32_t kMod = 65521;
    uint32_t a = adler & 0xffff, b = adler >> 16;
    while (n) {
        size_t block = n < 5552 ? n : 5552;   // as many as 32 bits can hold before the remainder is taken
        n -= block;
        for (; block; block--) a += *p++, b += a;
        a %= kMod, b %= kMod;
    }
    return b << 16 | a;
}

}  // namespace smg::checksum
