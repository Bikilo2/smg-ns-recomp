// SPDX-License-Identifier: GPL-3.0-or-later
// The first SDL gamepad as the guest's player 1 (a Pro Controller). Buttons go by their printed letters: Xbox A is A.
// A controller with motion sensors brings its own (motion.h, SMG_GYRO=0 leaves them off); else the mouse and the sticks
// stand in for them (pointer.cpp).
#include "pad.h"
#include "motion.h"
#include "picker.h"
#include "pointer.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>

#include <SDL3/SDL.h>

#include "nxrt/input_source.h"

namespace smg::pad {
namespace {

using namespace nxrt::hid;

std::shared_ptr<ManualInputSource> g_source;
SDL_Gamepad* g_pad = nullptr;
bool g_sensed = false;   // this pad's motion sensors are on
smg::motion::Fusion g_fusion;
Uint64 g_last = 0;

void open_first() {
    int n = 0;
    SDL_JoystickID* ids = SDL_GetGamepads(&n);
    if (ids && n > 0 && (g_pad = SDL_OpenGamepad(ids[0])))
        std::fprintf(stderr, "pad: %s connected\n", SDL_GetGamepadName(g_pad));
    const char* gyro = std::getenv("SMG_GYRO");
    g_sensed = g_pad && !(gyro && !std::strcmp(gyro, "0")) && SDL_GamepadHasSensor(g_pad, SDL_SENSOR_GYRO) &&
               SDL_GamepadHasSensor(g_pad, SDL_SENSOR_ACCEL) && SDL_SetGamepadSensorEnabled(g_pad, SDL_SENSOR_GYRO, true) &&
               SDL_SetGamepadSensorEnabled(g_pad, SDL_SENSOR_ACCEL, true);
    g_fusion.reset();
    if (g_sensed) std::fprintf(stderr, "pad: using its motion sensors\n");
    SDL_free(ids);
}

int32_t axis(SDL_GamepadAxis a) {
    const int v = SDL_GetGamepadAxis(g_pad, a);
    return v > -4000 && v < 4000 ? 0 : (v < -32767 ? -32767 : v);   // dead zone
}

}  // namespace

void start() {
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) {
        std::fprintf(stderr, "pad: %s\n", SDL_GetError());
        return;
    }
    g_source = std::make_shared<ManualInputSource>();
    smg::picker::start();
    update();
    set_input_source(g_source);
}

void update() {
    if (!g_source) return;
    if (g_pad && !SDL_GamepadConnected(g_pad)) {
        std::fprintf(stderr, "pad: disconnected\n");
        SDL_CloseGamepad(g_pad);
        g_pad = nullptr;
        g_sensed = false;
    }
    if (!g_pad) open_first();

    InputSnapshot s{};
    NpadInput& p = s.npad[0];
    p.connected = true;   // stays "connected" without a pad, so the game does not stop at the controller screen
    p.style = NpadStyle::FullKey;
    if (g_pad) {
        const struct { SDL_GamepadButton from; NpadButtonBit to; } map[] = {
            {SDL_GAMEPAD_BUTTON_SOUTH, kBtnA},          {SDL_GAMEPAD_BUTTON_EAST, kBtnB},
            {SDL_GAMEPAD_BUTTON_WEST, kBtnX},           {SDL_GAMEPAD_BUTTON_NORTH, kBtnY},
            {SDL_GAMEPAD_BUTTON_LEFT_STICK, kBtnStickL}, {SDL_GAMEPAD_BUTTON_RIGHT_STICK, kBtnStickR},
            {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, kBtnL},  {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, kBtnR},
            {SDL_GAMEPAD_BUTTON_START, kBtnPlus},       {SDL_GAMEPAD_BUTTON_BACK, kBtnMinus},
            {SDL_GAMEPAD_BUTTON_DPAD_LEFT, kBtnLeft},   {SDL_GAMEPAD_BUTTON_DPAD_UP, kBtnUp},
            {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, kBtnRight}, {SDL_GAMEPAD_BUTTON_DPAD_DOWN, kBtnDown},
        };
        for (const auto& m : map)
            if (SDL_GetGamepadButton(g_pad, m.from)) p.buttons |= btn(m.to);
        if (SDL_GetGamepadAxis(g_pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > 8000) p.buttons |= btn(kBtnZL);
        if (SDL_GetGamepadAxis(g_pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > 8000) p.buttons |= btn(kBtnZR);
        // SDL's y grows downwards, the console's upwards
        p.left = {axis(SDL_GAMEPAD_AXIS_LEFTX), -axis(SDL_GAMEPAD_AXIS_LEFTY)};
        p.right = {axis(SDL_GAMEPAD_AXIS_RIGHTX), -axis(SDL_GAMEPAD_AXIS_RIGHTY)};
    }
    const Uint64 now = SDL_GetTicksNS();
    const float dt = g_last ? std::clamp((now - g_last) * 1e-9f, 0.0f, 0.05f) : 0.0f;
    g_last = now;
    float turning = 0;   // rad/s, as the sensors tell
    bool sensed = false;
    float gyro[3], accel[3];
    if (g_pad && g_sensed && SDL_GetGamepadSensorData(g_pad, SDL_SENSOR_GYRO, gyro, 3) &&
        SDL_GetGamepadSensorData(g_pad, SDL_SENSOR_ACCEL, accel, 3)) {
        g_fusion.add(gyro, accel, dt, p.six_axis);
        turning = std::sqrt(gyro[0] * gyro[0] + gyro[1] * gyro[1] + gyro[2] * gyro[2]);
        sensed = true;
    }
    smg::pointer::apply(p, sensed, turning);
    smg::picker::apply(p);   // last: an open list keeps everything from the game
    g_source->set(s);
}

}  // namespace smg::pad
