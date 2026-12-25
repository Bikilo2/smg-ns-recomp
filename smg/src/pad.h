// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

namespace smg::pad {
// Both run on the window thread, which owns SDL. start() after SDL_Init(video), update() every few milliseconds.
void start();
void update();
}
