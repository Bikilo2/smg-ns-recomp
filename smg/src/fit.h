// SPDX-License-Identifier: GPL-3.0-or-later
// Where the game's picture goes in a window of another shape: as large as fits, centred, black bars on the rest.
#pragma once

namespace smg {

struct Fit { int x, y, w, h; };

inline Fit fit_picture(int width, int height, int aspect_w, int aspect_h) {
    if (width <= 0 || height <= 0 || aspect_w <= 0 || aspect_h <= 0) return {0, 0, width, height};
    int w = width, h = static_cast<int>((static_cast<long long>(width) * aspect_h + aspect_w / 2) / aspect_w);
    if (h > height) {
        h = height;
        w = static_cast<int>((static_cast<long long>(height) * aspect_w + aspect_h / 2) / aspect_h);
    }
    if (w > width - 2) w = width;   // rounding, not a bar
    if (h > height - 2) h = height;
    return {(width - w) / 2, (height - h) / 2, w, h};
}

}  // namespace smg
