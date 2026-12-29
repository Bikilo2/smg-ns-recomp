// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

namespace smg::png {

// The game's textures are PNGs, and much of its start is spent in libpng's row filters and zlib, which as translated
// code are slow, and textures are decoded on other cores. This runs them natively instead. `version` is that of the game's `main`, such as "1.3.1". Before the guest runs.
void install(const char* version);

}  // namespace smg::png
