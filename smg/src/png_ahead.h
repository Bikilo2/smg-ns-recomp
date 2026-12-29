// SPDX-License-Identifier: GPL-3.0-or-later
// The game decodes its textures one after the other on one thread. Their files are known a few jobs ahead, so they are
// decoded on other cores (png_decode.h) and only copied where the game wants them when their turn comes.
#pragma once

#include <cstdint>

#include "nxrt/hooks.h"

namespace smg::png {

// [TextureImageDecode]'s two stages: the one that reads a job's header, and the one that decodes one of its pictures
int probe_job(Ctx* c, uint64_t, void*);
int decode_picture(Ctx* c, uint64_t, void*);

}  // namespace smg::png
