// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

namespace smg::resolution {

// Makes the game render at the size SMG_RESOLUTION names (sizes.h), or with "auto" at the one that suits the display.
// `version` is that of the game's `main`, such as "1.3.1". Before the guest runs, after the window is open; without the
// variable nothing is hooked.
void install(const char* version);

// The size of the picture the game renders, for those who need its shape.
void picture_shape(int& width, int& height);

}  // namespace smg::resolution
