// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

namespace smg::png {

// The game's textures are PNGs, and much of its start is spent in libpng's row filters and zlib's checksums, which as translated
// code are slow. This runs them natively instead. `version` is that of the game's `main`, such as "1.3.1". Before the guest runs.
void install(const char* version);

}  // namespace smg::png
