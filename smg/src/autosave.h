// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

namespace smg::autosave {

// With SMG_AUTOSAVE_MINUTES set, keeps dated copies of the save while the game runs: one at the start and one every so many
// minutes, when it has changed since the last. SMG_AUTOSAVE_KEEP of them stay (10 without it).
void start();

}  // namespace smg::autosave
