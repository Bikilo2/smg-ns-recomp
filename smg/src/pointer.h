// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <SDL3/SDL.h>

#include "nxrt/input_source.h"

namespace smg::pointer {
void install();                             // the hook that puts the game's pointer on the cursor
// window thread: the mouse and the sticks as the pad's motion sensor and buttons. With `sensed` the pad brings motion of its
// own, turning at `turning` rad/s, which stays unless the mouse or the pointing stick has the pointer.
void apply(nxrt::hid::NpadInput& pad, bool sensed, float turning);
}
