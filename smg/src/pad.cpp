// SPDX-License-Identifier: GPL-3.0-or-later
// The first SDL gamepad as the guest's player 1 (a Pro Controller). Buttons go by their printed letters: Xbox A is A.
// The motion sensor comes from the mouse (pointer.cpp).
#include "pad.h"
#include "picker.h"
#include "pointer.h"

#include <cstdio>
#include <memory>

#include <SDL3/SDL.h>

#include "nxrt/input_source.h"

namespace smg::pad {
namespace {

using namespace nxrt::hid;

std::shared_ptr<ManualInputSource> g_source;
SDL_Gamepad* g_pad = nullptr;

void open_first() {
    int n = 0;
    SDL_JoystickID* ids = SDL_GetGamepads(&n);
    if (ids && n > 0 && (g_pad = SDL_OpenGamepad(ids[0])))
        std::fprintf(stderr, "pad: %s connected\n", SDL_GetGamepadName(g_pad));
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
    smg::pointer::apply(p);
    smg::picker::apply(p);   // last: an open list keeps everything from the game
    g_source->set(s);
}

}  // namespace smg::pad
