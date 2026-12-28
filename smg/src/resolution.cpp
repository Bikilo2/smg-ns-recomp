// SPDX-License-Identifier: GPL-3.0-or-later
// Output sizes other than the game's 1920x1080 in TV mode (sizes.h). The sizes are constants in `main`, and the factor by
// which it scales the Wii picture is capped at 3 there, whatever romfs/hagi.config asks for. Hooks right after those
// instructions replace the values in the registers, so the game's files stay as they are. The handheld sizes are left alone.
//
// The addresses are the hook points, listed again in sites/sites-main-*.txt (the lifter only compiles hooks in where a
// site is listed).
#include "resolution.h"
#include "sizes.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>

#include <SDL3/SDL.h>
#include <nxrecomp/ctx.h>

#include "nxrt/hooks.h"

namespace smg::resolution {
namespace {

uint32_t kWidth = 1920, kHeight = 1080, kBufferHeight, kScale;   // of the chosen size, set before any hook exists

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

// Wider than 16:9. The game asks whether the screen is wide and then takes 16:9 and a screen 832 units across; both grow
// with the picture's width.
float g_aspect = 16.0f / 9.0f;
uint32_t g_units = 832;
uint32_t float_bits(float f) {
    uint32_t u;
    std::memcpy(&u, &f, sizeof u);
    return u;
}
void screen_units(Ctx* c, uint64_t, void*) { c->x[0] = c->x[0] == 832 ? g_units : c->x[0]; }
void aspect_result(Ctx* c, uint64_t, void*) { c->v[0].f[0] = g_aspect; }
void camera_aspect(Ctx* c, uint64_t, void*) { c->v[9].f[0] = g_aspect; }
void units_in_w8(Ctx* c, uint64_t, void*) {
    if (static_cast<uint32_t>(c->x[8]) == float_bits(832.0f)) c->x[8] = float_bits(static_cast<float>(g_units));
}

// A projection the renderer is about to use: x8 its data, s0 its x scale. The HUD and menus are flat (type 1), centred and
// 608 units wide, drawn to be stretched over a 16:9 screen. On a wider one they keep to the middle 16:9 instead.
void flat_projection(Ctx* c, uint64_t, void*) {
    const auto* d = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(c->x[8]));
    uint32_t type;
    float x, tx;
    std::memcpy(&type, d + 0x98, 4);
    std::memcpy(&x, d + 0x80, 4);
    std::memcpy(&tx, d + 0x84, 4);
    if (type == 1 && tx == 0.0f && std::abs(x - 2.0f / 608.0f) < 1e-6f) c->v[0].f[0] = x * (16.0f / 9.0f) / g_aspect;
}

// What is tied to a place on screen (labels over things in 3D, the star pointer) is converted between screen units and the
// layout's 608. The layout covers the middle 16:9 only, so the conversions scale by that width and centre on the whole one.
float layout_span() { return g_units * (16.0f / 9.0f) / g_aspect; }   // screen units the 608 cover
void layout_to_screen(Ctx* c, uint64_t, void*) { c->v[0].f[0] = layout_span(); }   // s0: the width it multiplies by
void screen_to_layout(Ctx* c, uint64_t, void*) {   // x * 608 / s0 + s1
    c->v[0].f[0] = layout_span();
    c->v[1].f[0] = -304.0f * g_units / layout_span();
}

// What covers the whole screen (a page, the dimming behind a dialog) has to cover all of a wider one. Such a picture is at
// least the layout's 608x456: x1 is its block in the layout file (size at 0x44), about to be built. Widened by as much as the
// screen is, which also holds for those the game draws at 608/832 of their size.
void full_screen_pane(Ctx* c, uint64_t, void*) {
    auto* block = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(c->x[1]));
    float w, h;
    std::memcpy(&w, block + 0x44, 4);
    std::memcpy(&h, block + 0x48, 4);
    // the widths such pictures have; exact, so a layout built again is not widened twice
    if ((w != 608.0f && w != 810.0f && w != 812.0f && w != 832.0f && w != 1400.0f) || h < 440.0f) return;
    if (block[9] != 4) return;   // placed by its centre: one placed by a corner would only grow to one side
    // the pause menu's 1400 is enough up to 24:10
    if (w == 1400.0f && g_units <= 1400) return;
    const float wide = w == 1400.0f ? static_cast<float>(g_units) : w * g_aspect * 9.0f / 16.0f;
    std::memcpy(block + 0x44, &wide, 4);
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
// only for a picture wider than 16:9
constexpr Point kWide[] = {
    {0x710001d6f0, 0x710001da00, 0x710001da00, screen_units},
    {0x7100093214, 0x7100092dd4, 0x710008f7a4, aspect_result},
    {0x71000e54c4, 0x71000e73c4, 0x71000e6d04, camera_aspect},
    {0x710009e4d8, 0x71000a25c8, 0x71000a1208, units_in_w8},
    {0x710012c1fc, 0x710012d3ac, 0x710012db9c, units_in_w8},
    {0x710002a2e0, 0x7100028880, 0x7100028880, flat_projection},
    {0x710001d674, 0x710001d984, 0x710001d984, layout_to_screen},
    {0x710009cb20, 0x710009c6e0, 0x710009ba80, layout_to_screen},
    {0x71000567dc, 0x7100053b0c, 0x710005088c, screen_to_layout},
    {0x7100135d50, 0x7100138990, 0x7100138c10, full_screen_pane},
};

}  // namespace

void picture_shape(int& width, int& height) {
    width = static_cast<int>(kWidth), height = static_cast<int>(kHeight);
}

namespace {

// The size for the primary display as the game starts, in the display's own pixels. SDL's video is up: the window is open.
const Size* detected_size() {
    const SDL_DisplayMode* mode = SDL_GetDesktopDisplayMode(SDL_GetPrimaryDisplay());
    if (!mode) {
        std::fprintf(stderr, "resolution: the display's size is unknown: %s\n", SDL_GetError());
        return nullptr;
    }
    const float density = mode->pixel_density > 0.0f ? mode->pixel_density : 1.0f;
    const int width = static_cast<int>(std::lround(mode->w * density)), height = static_cast<int>(std::lround(mode->h * density));
    const Size& size = size_for_display(width, height);
    std::fprintf(stderr, "resolution: display %dx%d, chose %s\n", width, height, size.name);
    return &size;
}

}  // namespace

void install(const char* version) {
    const char* wanted = std::getenv("SMG_RESOLUTION");
    if (!wanted) return;
    const Size* size = std::find_if(std::begin(kSizes), std::end(kSizes), [&](const Size& s) { return !std::strcmp(s.name, wanted); });
    if (!std::strcmp(wanted, "auto")) size = detected_size();
    else if (size == std::end(kSizes)) return;
    if (!size || (size->width == 1920 && size->height == 1080)) return;   // the game's own: nothing to hook
    kWidth = size->width;
    kHeight = size->height;
    kScale = kWidth / 640;
    kBufferHeight = 528 * kScale;   // the frame buffers hold the whole Wii picture: 1584 at 1080p
    const bool v100 = !std::strcmp(version, "1.0.0"), v120 = !std::strcmp(version, "1.2.0");
    for (const Point& p : kPoints) nxrt::hook_add_inline(v100 ? p.v100 : v120 ? p.v120 : p.v131, p.hook);
    if (kWidth * 9 <= kHeight * 16) return;
    g_aspect = static_cast<float>(kWidth) / kHeight;
    g_units = static_cast<uint32_t>(832.0f * g_aspect * 9.0f / 16.0f / 2.0f + 0.5f) * 2;
    for (const Point& p : kWide) nxrt::hook_add_inline(v100 ? p.v100 : v120 ? p.v120 : p.v131, p.hook);
    std::fprintf(stderr, "resolution: aspect %.3f, screen %u units wide\n", g_aspect, g_units);
}

}  // namespace smg::resolution
