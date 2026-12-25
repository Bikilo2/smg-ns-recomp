// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <SDL3/SDL.h>

#include "nxrt/input_source.h"

namespace smg::pointer {
void install();                             // the hook that puts the game's pointer on the cursor
void apply(nxrt::hid::NpadInput& pad);      // window thread: the mouse as the pad's motion sensor and buttons
}
