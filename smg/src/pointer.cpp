// SPDX-License-Identifier: GPL-3.0-or-later
// The star pointer, with the mouse or with a gamepad alone.
//
// Mouse: left button A, right button ZR. Gamepad: clicking the right stick switches that stick between the camera and the
// pointer; while it points, RB is also A (the right thumb is busy) and clicking the left stick centres the pointer. The game
// uses neither stick click itself. Whichever of the two moved last has the pointer.
//
// The game points with the controller's motion sensor, and only shows a pointer while that reports a turned pad. So the
// mouse moves a virtual pad (yaw left/right, pitch up/down, relative to lying flat; x right, y away from the player, z up),
// and a hook replaces the screen position the game computed from it with the cursor's, which makes the two match.
#include "pointer.h"
#include "fit.h"
#include "resolution.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>

#include <nxrecomp/ctx.h>

#include "nxrt/hooks.h"

namespace smg::pointer {
namespace {

using namespace nxrt::hid;

constexpr float kDegrees = 3.14159265f / 180.0f;
constexpr float kTurn = 2.0f * 3.14159265f;
constexpr float kHalfWidth = 25.0f * kDegrees;   // the virtual pad's turn from the middle of the picture to its side edge
// sites/sites-main-*.txt. v1.0.0: before "stp s1, s2, [x20]" of the pointer calculation; s0 and s4 are checked for "off
// screen" after it. v1.2.0 compiled it differently: before the check, x in s4 (and |x| in s1), y in s2 (and |y| in s0).
// v1.3.1 has the same instructions as v1.2.0 there.
constexpr uint64_t kPositionStore100 = 0x71004c7f70;
constexpr uint64_t kPositionStore120 = 0x71004ccf30;
constexpr uint64_t kPositionStore131 = 0x71004cce50;
constexpr float kStickSpeed = 1.4f;    // window half-widths per second, stick fully pushed
constexpr float kStickZone = 0.18f;
std::atomic<float> g_x{0}, g_y{0};   // the cursor, -1..1 across the picture, y down
std::atomic<bool> g_active{false};   // the cursor is ours, not the game's
bool g_stick_points = false;          // the right stick moves the pointer, not the camera
bool g_mouse_has_it = true;
float g_mouse_x = -1, g_mouse_y = -1;
uint64_t g_buttons_before = 0;
float g_yaw = 0, g_pitch = 0;
Uint64 g_last = 0;

void first_use() {
    static std::atomic<bool> told{false};
    if (!told.exchange(true)) std::fprintf(stderr, "pointer: the game's star pointer is hooked\n");
}

void set_position_100(Ctx* c, uint64_t, void*) {
    first_use();
    if (!g_active) return;   // neither mouse nor stick: the game's own result
    const float x = g_x, y = g_y;
    c->v[0].f[0] = c->v[1].f[0] = x;
    c->v[4].f[0] = c->v[2].f[0] = y;
}

void set_position_120(Ctx* c, uint64_t, void*) {
    first_use();
    if (!g_active) return;
    const float x = g_x, y = g_y;
    c->v[4].f[0] = x;
    c->v[2].f[0] = y;
    c->v[1].f[0] = std::fabs(x);
    c->v[0].f[0] = std::fabs(y);
}

}  // namespace

void install() {   // only the hook of the lifted version ever runs
    nxrt::hook_add_inline(kPositionStore100, set_position_100);
    nxrt::hook_add_inline(kPositionStore120, set_position_120);
    nxrt::hook_add_inline(kPositionStore131, set_position_120);
}

void apply(NpadInput& pad) {
    const Uint64 now = SDL_GetTicksNS();
    const float dt = g_last ? std::clamp((now - g_last) * 1e-9f, 0.001f, 0.05f) : 0.005f;
    g_last = now;

    int w = 0, h = 0, count = 0;
    SDL_Window** windows = SDL_GetWindows(&count);   // the size without the mouse being over it
    if (windows && count > 0) SDL_GetWindowSize(windows[0], &w, &h);
    SDL_free(windows);
    int picture_w = 16, picture_h = 9;
    smg::resolution::picture_shape(picture_w, picture_h);
    const float aspect = static_cast<float>(picture_w) / picture_h;   // of the game's picture, black bars around it
    const Fit picture = fit_picture(w, h, picture_w, picture_h);

    // the gamepad: the two stick clicks are ours
    const uint64_t pressed = pad.buttons & ~g_buttons_before;
    g_buttons_before = pad.buttons;
    bool jumped = false;
    if (pressed & btn(kBtnStickR)) g_stick_points = !g_stick_points;
    pad.buttons &= ~btn(kBtnStickR);
    float stick_x = 0, stick_y = 0;
    if (g_stick_points) {
        stick_x = pad.right.x / 32767.0f;
        stick_y = -pad.right.y / 32767.0f;   // window coordinates, y down
        pad.right = {0, 0};
        if (pad.buttons & btn(kBtnR)) pad.buttons |= btn(kBtnA);   // R stays: the file screen asks for it
        if (pressed & btn(kBtnStickL)) {
            g_x = 0;
            g_y = 0;
            jumped = true;
        }
        pad.buttons &= ~btn(kBtnStickL);
        if ((pressed & btn(kBtnStickR)) || jumped) g_mouse_has_it = false;
    }

    float x = 0, y = 0;
    const SDL_MouseButtonFlags held = SDL_GetMouseState(&x, &y);
    const bool over = SDL_GetMouseFocus() != nullptr && w > 0 && h > 0;
    // a parked cursor must not take the pointer back from the stick: only moving or clicking does
    if (over && (x != g_mouse_x || y != g_mouse_y || held)) {
        if (g_mouse_x >= 0 || held) g_mouse_has_it = true;
        g_mouse_x = x;
        g_mouse_y = y;
    }
    const float push = std::hypot(stick_x, stick_y);
    if (push > kStickZone) {
        if (g_mouse_has_it) g_mouse_has_it = false;
        const float scale = std::min(1.0f, (push - kStickZone) / (1 - kStickZone)) / push * kStickSpeed * dt;
        g_x = std::clamp(g_x + stick_x * scale, -1.0f, 1.0f);
        g_y = std::clamp(g_y + stick_y * scale * aspect, -1.0f, 1.0f);   // the same speed on screen both ways
    } else if (g_mouse_has_it && over) {
        g_x = std::clamp(2 * (x - picture.x) / picture.w - 1, -1.0f, 1.0f);   // over a bar: at the edge
        g_y = std::clamp(2 * (y - picture.y) / picture.h - 1, -1.0f, 1.0f);
    }
    if (g_mouse_has_it && over) {
        if (held & SDL_BUTTON_LMASK) pad.buttons |= btn(kBtnA);
        if (held & SDL_BUTTON_RMASK) pad.buttons |= btn(kBtnZR);
    }
    g_active = g_mouse_has_it ? over : true;

    float yaw = g_yaw, pitch = g_pitch;   // the mouse outside the window: the pointer stays where it was
    if (g_active) {
        yaw = -g_x * kHalfWidth;          // positive yaw turns left, positive pitch tilts up
        pitch = -g_y * kHalfWidth / aspect;
        // the game shows a pointer only while the pad is turned: not exactly level at dead centre
        if (std::fabs(yaw) < 0.002f && std::fabs(pitch) < 0.002f) yaw = 0.002f;
    }

    // a jump (centring) is not a turn: as a rate it would be read as a violent flick
    const float yaw_rate = jumped ? 0 : (yaw - g_yaw) / dt, pitch_rate = jumped ? 0 : (pitch - g_pitch) / dt;
    g_yaw = yaw;
    g_pitch = pitch;

    const float cy = std::cos(yaw), sy = std::sin(yaw), cp = std::cos(pitch), sp = std::sin(pitch);
    SixAxisSample& s = pad.six_axis;
    const float direction[9] = {cy, sy, 0, -sy * cp, cy * cp, sp, sy * sp, -cy * sp, cp};   // Rz(yaw) * Rx(pitch), by axis
    std::copy(std::begin(direction), std::end(direction), s.direction);
    s.accel[0] = 0;
    s.accel[1] = -sp;
    s.accel[2] = -cp;
    s.gyro[0] = pitch_rate / kTurn;           // revolutions per second, in the pad's own axes
    s.gyro[1] = yaw_rate * sp / kTurn;
    s.gyro[2] = yaw_rate * cp / kTurn;
    s.angle[0] = pitch / kTurn;
    s.angle[1] = 0;
    s.angle[2] = yaw / kTurn;
    s.at_rest = yaw_rate == 0 && pitch_rate == 0;
}

}  // namespace smg::pointer
