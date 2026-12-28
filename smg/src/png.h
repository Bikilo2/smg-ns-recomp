// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

namespace smg::png {

// The game's textures are PNGs, and most of its start is spent in libpng's Paeth filter, which as translated vector code is
// slow. This runs it natively instead. `version` is that of the game's `main`, such as "1.3.1". Before the guest runs.
void install(const char* version);

}  // namespace smg::png
