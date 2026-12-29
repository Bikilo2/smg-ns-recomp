// SPDX-License-Identifier: GPL-3.0-or-later
#include "hud.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

namespace smg::hud {
namespace {

std::atomic<bool> g_shown{[] {
    const char* e = std::getenv("SMG_FPS");
    return e && *e && std::strcmp(e, "0") != 0;
}()};

using Clock = std::chrono::steady_clock;
constexpr double kEvery = 0.5;   // seconds between new numbers: they can be read

struct Numbers {
    std::mutex mutex;
    Clock::time_point since{}, last{};
    unsigned frames = 0, waits = 0;
    double worst = 0, waited = 0;
    char text[64] = "-- FPS";
} g;

// 5 x 7 pixels, one byte a row, the left pixel in bit 4
struct Glyph {
    char c;
    uint8_t rows[7];
};
constexpr Glyph kFont[] = {
    {'0', {14, 17, 19, 21, 25, 17, 14}}, {'1', {4, 12, 4, 4, 4, 4, 14}},     {'2', {14, 17, 1, 2, 4, 8, 31}},
    {'3', {31, 2, 4, 2, 1, 17, 14}},     {'4', {2, 6, 10, 18, 31, 2, 2}},    {'5', {31, 16, 30, 1, 1, 17, 14}},
    {'6', {6, 8, 16, 30, 17, 17, 14}},   {'7', {31, 1, 2, 4, 8, 8, 8}},      {'8', {14, 17, 17, 14, 17, 17, 14}},
    {'9', {14, 17, 17, 15, 1, 2, 12}},   {'A', {14, 17, 17, 31, 17, 17, 17}}, {'F', {31, 16, 16, 30, 16, 16, 16}},
    {'G', {14, 17, 16, 23, 17, 17, 15}}, {'L', {16, 16, 16, 16, 16, 16, 31}}, {'M', {17, 27, 21, 21, 17, 17, 17}},
    {'P', {30, 17, 17, 30, 16, 16, 16}}, {'S', {15, 16, 16, 14, 1, 1, 30}},  {'X', {17, 17, 10, 4, 10, 17, 17}},
    {'.', {0, 0, 0, 0, 0, 12, 12}},      {'-', {0, 0, 0, 31, 0, 0, 0}},
};

}  // namespace

bool shown() { return g_shown; }

void toggle() {
    std::lock_guard lock(g.mutex);
    g.last = {};   // the time without the readout is not a long frame
    g.frames = g.waits = 0;
    g.worst = g.waited = 0;
    std::strcpy(g.text, "-- FPS");
    g_shown = !g_shown;
}

void frame() {
    const Clock::time_point now = Clock::now();
    std::lock_guard lock(g.mutex);
    if (g.last == Clock::time_point{}) {
        g.since = g.last = now;
        return;
    }
    g.worst = std::max(g.worst, std::chrono::duration<double, std::milli>(now - g.last).count());
    g.last = now;
    g.frames++;
    const double span = std::chrono::duration<double>(now - g.since).count();
    if (span < kEvery) return;
    char lag[24] = "";
    if (g.waits) std::snprintf(lag, sizeof lag, "  LAG %.1f MS", g.waited / g.waits);
    std::snprintf(g.text, sizeof g.text, "%.0f FPS  %.1f MS  MAX %.1f%s", g.frames / span, 1000 * span / g.frames, g.worst, lag);
    g.since = now;
    g.frames = g.waits = 0;
    g.worst = g.waited = 0;
}

void latency(double ms) {
    std::lock_guard lock(g.mutex);
    g.waited += ms;
    g.waits++;
}

void picture(uint32_t scale, std::vector<uint32_t>& pixels, uint32_t& width, uint32_t& height) {
    char text[sizeof g.text];
    {
        std::lock_guard lock(g.mutex);
        std::memcpy(text, g.text, sizeof text);
    }
    scale = std::clamp(scale, 1u, kMaxHeight / 9);
    const auto length = static_cast<uint32_t>(std::min<size_t>(std::strlen(text), (kMaxWidth / scale - 1) / 6));
    width = (length * 6 + 1) * scale;   // a letter is 5 wide and 1 apart, with 1 around the line
    height = 9 * scale;
    pixels.assign(size_t{width} * height, 0xff000000u);
    for (uint32_t i = 0; i < length; i++)
        for (const Glyph& g5 : kFont) {
            if (g5.c != text[i]) continue;
            for (uint32_t y = 0; y < 7 * scale; y++)
                for (uint32_t x = 0; x < 5 * scale; x++)
                    if (g5.rows[y / scale] & (16 >> (x / scale))) pixels[(y + scale) * width + (i * 6 + 1) * scale + x] = 0xffffffffu;
            break;
        }
}

}  // namespace smg::hud
