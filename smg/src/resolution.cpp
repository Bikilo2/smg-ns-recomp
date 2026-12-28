// SPDX-License-Identifier: GPL-3.0-or-later
// 2560x1440 and 3840x2160 output. The game renders 1920x1080 in TV mode: the sizes are constants in `main`, and the factor by which it
// scales the Wii picture is capped at 3 there, whatever romfs/hagi.config asks for. Hooks right after those instructions
// replace the values in the registers, so the game's files stay as they are. The handheld sizes are left alone.
//
// The addresses are the hook points, listed again in sites/sites-main-*.txt (the lifter only compiles hooks in where a
// site is listed).
#include "resolution.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>

#include <nxrecomp/ctx.h>

#include "nxrt/hooks.h"

namespace smg::resolution {
namespace {

// Whole multiples of the Wii picture's 640: 4 and 6 (the game's own is 3)
struct Size {
    const char* name;
    uint32_t width, height;
};
constexpr Size kSizes[] = {{"1440p", 2560, 1440}, {"2160p", 3840, 2160}};
uint32_t kWidth, kHeight, kBufferHeight, kScale;   // of the chosen size, set before any hook exists

// What the game is about to use, at each hook point
void limit_width(Ctx* c, uint64_t, void*) { c->x[10] = std::clamp(static_cast<uint32_t>(c->x[8]), 640u, kWidth); }
void limit_height(Ctx* c, uint64_t, void*) { c->x[11] = std::clamp(static_cast<uint32_t>(c->x[9]), 360u, kHeight); }
void mode_width(Ctx* c, uint64_t, void*) { c->x[10] = kWidth; }     // the handheld size is picked over it afterwards
void mode_height(Ctx* c, uint64_t, void*) { c->x[11] = kHeight; }
void args_x4_x5(Ctx* c, uint64_t, void*) { c->x[4] = kWidth, c->x[5] = kHeight; }
void args_x1_x2(Ctx* c, uint64_t, void*) { c->x[1] = kWidth, c->x[2] = kHeight; }
void first_size(Ctx* c, uint64_t, void*) { c->x[9] = kWidth | static_cast<uint64_t>(kHeight) << 32; }
void buffer_x2_x3(Ctx* c, uint64_t, void*) { c->x[2] = kWidth, c->x[3] = kBufferHeight; }
void buffer_x4_x5(Ctx* c, uint64_t, void*) { c->x[4] = kWidth, c->x[5] = kBufferHeight; }
void buffer_x1_x2(Ctx* c, uint64_t, void*) { c->x[1] = kWidth, c->x[2] = kBufferHeight; }
void buffer_x1(Ctx* c, uint64_t, void*) { c->x[1] = kBufferHeight; }
void scale(Ctx* c, uint64_t, void*) {
    if (static_cast<uint32_t>(c->x[8]) != 3) return;   // only TV mode's: the handheld scale is lower
    static bool told = false;
    if (!told) std::fprintf(stderr, "resolution: rendering at %ux%u\n", kWidth, kHeight), told = true;
    c->x[8] = kScale;
}

// The game shifts all it draws left and up by 1/12 of a Wii pixel, as the console's pixel centres are at 7/12: the
// projection matrix gets -1/(12 * viewport) worked into it. On screen that is scale/12 pixels, which at 2160p is exactly
// half a pixel: the last column and row were never drawn. There the 12 is raised to give the 1/4 pixel of 1080p again.
void pixel_centre(Ctx* c, uint64_t, void*) {
    if (kScale >= 6) c->v[4].f[0] = 4.0f * kScale;
}

struct Point {
    uint64_t v100, v120, v131;
    nxrt::InlineHookFn hook;
};
constexpr Point kPoints[] = {
    {0x71000024b0, 0x71000024b0, 0x71000024b0, limit_width},    // the size the output is clamped to
    {0x71000024bc, 0x71000024bc, 0x71000024bc, limit_height},
    {0x710023ed64, 0x710023b970, 0x710023dd34, mode_width},     // the size of TV mode
    {0x710023ed74, 0x710023b980, 0x710023dd44, mode_height},
    {0x71004cea60, 0x71004d3ba0, 0x71004d3ac0, mode_width},
    {0x71004cea70, 0x71004d3bb0, 0x71004d3ad0, mode_height},
    {0x710023f4b4, 0x710023c0c4, 0x710023e484, args_x4_x5},
    {0x710056e9d8, 0x7100575408, 0x7100576638, args_x1_x2},
    {0x710056e50c, 0x7100574f3c, 0x710057616c, first_size},
    {0x7100228bd0, 0x7100226120, 0x71002281e0, buffer_x2_x3},
    {0x710023a7f4, 0x7100237bf4, 0x7100239af4, buffer_x4_x5},
    {0x710053b658, 0x7100541048, 0x7100541918, buffer_x1_x2},
    {0x71001b4794, 0x71001b04b4, 0x71001b0774, buffer_x1},
    {0x710053b12c, 0x7100540b1c, 0x71005413ec, scale},
    {0x710002a388, 0x7100028928, 0x7100028928, pixel_centre},
};

}  // namespace

void install(const char* version) {
    const char* wanted = std::getenv("SMG_RESOLUTION");
    if (!wanted) return;
    const Size* size = std::find_if(std::begin(kSizes), std::end(kSizes), [&](const Size& s) { return !std::strcmp(s.name, wanted); });
    if (size == std::end(kSizes)) return;
    kWidth = size->width;
    kHeight = size->height;
    kBufferHeight = kHeight * 22 / 15;   // the frame buffers are taller than the picture: 1584 at 1080p
    kScale = kWidth / 640;
    const bool v100 = !std::strcmp(version, "1.0.0"), v120 = !std::strcmp(version, "1.2.0");
    for (const Point& p : kPoints) nxrt::hook_add_inline(v100 ? p.v100 : v120 ? p.v120 : p.v131, p.hook);
}

}  // namespace smg::resolution
