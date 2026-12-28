// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

namespace smg::resolution {

// Makes the game render at 2560x1440 or 3840x2160 if SMG_RESOLUTION is 1440p or 2160p. `version` is that of the game's `main`, such as "1.3.1".
// Before the guest runs; without the variable nothing is hooked.
void install(const char* version);

}  // namespace smg::resolution
