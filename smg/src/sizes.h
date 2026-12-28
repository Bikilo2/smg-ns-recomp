// SPDX-License-Identifier: GPL-3.0-or-later
// The sizes the game can be made to render at, and which of them suits a display.
#pragma once

#include <cstdint>
#include <iterator>

namespace smg::resolution {

// The game scales the Wii picture's 640 by a whole number, so a render width is a multiple of it. A display whose width is
// none (3440) gets a larger picture of the same shape, scaled down into the window. `display_*` is what a size is made for.
struct Size {
    const char* name;
    uint32_t width, height, display_width, display_height;
};
constexpr Size kSizes[] = {
    {"1080p", 1920, 1080, 1920, 1080},   // the game's own
    {"1440p", 2560, 1440, 2560, 1440},
    {"2160p", 3840, 2160, 3840, 2160},
    {"1080p-21:9", 2560, 1080, 2560, 1080},
    {"1440p-21:9", 3840, 1608, 3440, 1440},
    {"1600p-24:10", 3840, 1600, 3840, 1600},
    {"1080p-32:9", 3840, 1080, 3840, 1080},   // also 5120x1440
};
constexpr bool widths_are_whole() {
    for (const Size& s : kSizes)
        if (s.width % 640) return false;
    return true;
}
static_assert(widths_are_whole());

// The largest size of the display's shape (within 3%) that is not made for a larger one. A display of another shape, such
// as 16:10, gets the largest 16:9 size that fits, with bars. 2% to spare: fractional scaling rounds a display's size.
inline const Size& size_for_display(int width, int height) {
    const auto fits = [&](const Size& s) { return s.display_width <= width * 1.02 && s.display_height <= height * 1.02; };
    const auto shaped = [](const Size& s, double aspect) {
        const double a = static_cast<double>(s.display_width) / s.display_height;
        return a > aspect * 0.97 && a < aspect * 1.03;
    };
    for (const double aspect : {height > 0 ? static_cast<double>(width) / height : 0.0, 16.0 / 9.0}) {
        const Size* best = nullptr;
        for (const Size& s : kSizes)
            if (shaped(s, aspect) && fits(s) && (!best || s.display_height > best->display_height)) best = &s;
        if (best) return *best;
    }
    return kSizes[0];
}

}  // namespace smg::resolution
