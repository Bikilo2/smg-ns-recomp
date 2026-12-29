// SPDX-License-Identifier: GPL-3.0-or-later
// The frame rate readout in the corner: its numbers and its picture. F3 shows and hides it; SMG_FPS=1 starts with it.
#pragma once

#include <cstdint>
#include <vector>

namespace smg::hud {

constexpr uint32_t kMaxWidth = 2320, kMaxHeight = 72;   // of the picture, in pixels

bool shown();
void toggle();

// One frame was handed to the window now; and one was finished by the GPU `ms` after the game started to draw it
void frame();
void latency(double ms);

// The readout as pixels (grey, so the channel order does not matter), `scale` screen pixels to one of the font (1..8)
void picture(uint32_t scale, std::vector<uint32_t>& pixels, uint32_t& width, uint32_t& height);

}  // namespace smg::hud
