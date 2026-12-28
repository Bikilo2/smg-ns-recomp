// SPDX-License-Identifier: GPL-3.0-or-later
// PNG's Average and Paeth filters (RFC 2083 sections 6.5 and 6.6), undone in place.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdlib>

namespace smg::png {

// `row` holds `bytes` filtered bytes, `above` the decoded row before it. Bpp is the bytes of a pixel; the first pixel has
// nothing to its left. The pixel before is kept in locals, as reading it back from the row would wait for its store.
template <int Bpp>
inline void unfilter_paeth(uint8_t* row, const uint8_t* above, size_t bytes) {
    int left[Bpp] = {}, corner[Bpp] = {};
    for (size_t i = 0; i + Bpp <= bytes; i += Bpp) {
        for (int k = 0; k < Bpp; k++) {
            const int a = left[k], b = above[i + k], c = corner[k];
            const int to_a = std::abs(b - c), to_b = std::abs(a - c), to_c = std::abs(a + b - 2 * c);
            const int nearest = to_a <= to_b && to_a <= to_c ? a : to_b <= to_c ? b : c;
            left[k] = row[i + k] = static_cast<uint8_t>(row[i + k] + nearest);
            corner[k] = b;
        }
    }
}

template <int Bpp>
inline void unfilter_average(uint8_t* row, const uint8_t* above, size_t bytes) {
    int left[Bpp] = {};
    for (size_t i = 0; i + Bpp <= bytes; i += Bpp)
        for (int k = 0; k < Bpp; k++) left[k] = row[i + k] = static_cast<uint8_t>(row[i + k] + (left[k] + above[i + k]) / 2);
}

}  // namespace smg::png
