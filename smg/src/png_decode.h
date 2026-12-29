// SPDX-License-Identifier: GPL-3.0-or-later
// A reader for the PNG files the game's textures are: 8 bits, RGB or RGBA, not interlaced (RFC 2083). It gives what the
// game asks of its libpng, RGBA with opaque alpha where the file has none, and refuses everything else, so that the
// game's own decoder can have it.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>

#ifndef Z_PREFIX
#define Z_PREFIX  // the zlib in third_party/zlib is built with it
#endif
#include "../../third_party/zlib/zlib.h"
#include "checksum.h"
#include "png_filter.h"

namespace smg::png {

struct Header {
    uint32_t width, height;
    int bpp;  // bytes of a pixel in the file: 3 or 4
};

inline uint32_t be32(const uint8_t* p) {
    return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
}

// Reads the signature and IHDR; false for a file this reader does not take.
inline bool header(const uint8_t* file, size_t size, Header& out) {
    static const uint8_t kStart[16] = {0x89, 'P', 'N', 'G', 13, 10, 26, 10, 0, 0, 0, 13, 'I', 'H', 'D', 'R'};
    if (size < 33 || std::memcmp(file, kStart, sizeof kStart) != 0) return false;
    if (checksum::crc32(0, file + 12, 17) != be32(file + 29)) return false;
    out = {be32(file + 16), be32(file + 20), file[25] == 6 ? 4 : 3};
    // 4096 x 4096 is far above the game's own; the bound keeps a broken mod from asking for gigabytes on a thread
    return out.width - 1 < 16384 && out.height - 1 < 16384 && uint64_t(out.width) * out.height <= 1 << 24 &&
           file[24] == 8 && (file[25] == 2 || file[25] == 6) && file[26] == 0 && file[27] == 0 && file[28] == 0;
}

// The picture as width x height RGBA pixels without gaps; false if the file is not one this reader takes, or is damaged.
inline bool decode(const uint8_t* file, size_t size, Header& info, std::vector<uint8_t>& rgba) {
    if (!header(file, size, info)) return false;
    const size_t stride = size_t(info.width) * info.bpp;
    std::vector<uint8_t> raw((stride + 1) * info.height);  // each row behind the byte that names its filter

    z_stream z{};
    if (inflateInit(&z) != Z_OK) return false;
    z.next_out = raw.data();
    z.avail_out = static_cast<uInt>(raw.size());
    int state = Z_OK;
    bool ended = false, bad = false;
    for (size_t at = 33; !bad && !ended && size - at >= 12;) {
        const uint32_t length = be32(file + at);
        if (length > size - at - 12) break;
        const uint8_t* type = file + at + 4;
        const uint8_t* data = type + 4;
        if (std::memcmp(type, "IDAT", 4) == 0) {
            bad = state != Z_OK || checksum::crc32(0, type, size_t(length) + 4) != be32(data + length);
            if (!bad) {
                z.next_in = const_cast<Bytef*>(data);
                z.avail_in = length;
                if (length) state = inflate(&z, Z_NO_FLUSH);
                bad = (state != Z_OK && state != Z_STREAM_END) || z.avail_in != 0;
            }
        } else if (std::memcmp(type, "IEND", 4) == 0) {
            ended = true;
        } else {
            // tRNS would change the alpha; an unknown chunk that may not be skipped has a capital first letter
            bad = std::memcmp(type, "tRNS", 4) == 0 || (!(type[0] & 0x20) && std::memcmp(type, "PLTE", 4) != 0);
        }
        at += size_t(length) + 12;
    }
    inflateEnd(&z);
    if (bad || !ended || state != Z_STREAM_END || z.avail_out != 0) return false;

    rgba.resize(size_t(info.width) * info.height * 4);
    const std::vector<uint8_t> zeros(stride);
    const uint8_t* above = zeros.data();
    const size_t bpp = info.bpp;
    for (uint32_t y = 0; y < info.height; y++) {
        uint8_t* row = raw.data() + y * (stride + 1);
        const uint8_t filter = *row++;
        switch (filter) {
            case 0: break;
            case 1:
                for (size_t i = bpp; i < stride; i++) row[i] = static_cast<uint8_t>(row[i] + row[i - bpp]);
                break;
            case 2:
                for (size_t i = 0; i < stride; i++) row[i] = static_cast<uint8_t>(row[i] + above[i]);
                break;
            case 3: bpp == 4 ? unfilter_average<4>(row, above, stride) : unfilter_average<3>(row, above, stride); break;
            case 4: bpp == 4 ? unfilter_paeth<4>(row, above, stride) : unfilter_paeth<3>(row, above, stride); break;
            default: return false;
        }
        uint8_t* out = rgba.data() + size_t(y) * info.width * 4;
        if (bpp == 4) {
            std::memcpy(out, row, stride);
        } else {
            for (uint32_t x = 0; x < info.width; x++) {
                std::memcpy(out + 4 * x, row + 3 * x, 3);
                out[4 * x + 3] = 0xff;
            }
        }
        above = row;
    }
    return true;
}

}  // namespace smg::png
