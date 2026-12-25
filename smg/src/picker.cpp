// SPDX-License-Identifier: GPL-3.0-or-later
// The runtime posts a question (title, header, items) from the thread that waits for the answer and leaves drawing it to
// whoever owns the window. Here the list is drawn with SDL's built-in font into a picture of its own, which vk_bridge
// copies onto the game's image; the game sees no input while it is open.
#include "picker.h"

#include <algorithm>
#include <mutex>
#include <string>

#include <SDL3/SDL.h>

#include "nxrt/services_api.h"

namespace smg::picker {
namespace {

using namespace nxrt::hid;
namespace choice = nxrt::services::choiceui;
namespace keyboard = nxrt::services::swkbdui;

constexpr int kScale = 3;                          // the font is 8 pixels high
constexpr int kColumns = kWidth / kScale, kLines = kHeight / kScale;
constexpr int kRow = 12, kMargin = 12;

std::mutex g_mu;
std::vector<uint32_t> g_pixels;   // guarded by g_mu
uint64_t g_version = 0;           // guarded by g_mu; 0: no list open

uint64_t g_id = 0;
choice::Request g_request;
int g_selected = 0, g_top = 0, g_rows = 1;   // g_rows: entries the last draw() fitted, one page
uint32_t g_held = 0;              // the navigation inputs of the last call, to act on a press once
uint64_t g_repeat_at = 0;
bool g_swallow = false;

enum Nav : uint32_t { kUp = 1, kDown = 2, kChoose = 4, kBack = 8, kLeft = 16, kRight = 32 };
constexpr uint32_t kMoves = kUp | kDown | kLeft | kRight;   // these repeat while held

uint32_t navigation(const NpadInput& p) {
    const bool* key = SDL_GetKeyboardState(nullptr);
    uint32_t n = 0;
    if ((p.buttons & btn(kBtnUp)) || p.left.y > 16000 || key[SDL_SCANCODE_UP]) n |= kUp;
    if ((p.buttons & btn(kBtnDown)) || p.left.y < -16000 || key[SDL_SCANCODE_DOWN]) n |= kDown;
    if ((p.buttons & btn(kBtnLeft)) || p.left.x < -16000 || key[SDL_SCANCODE_LEFT]) n |= kLeft;
    if ((p.buttons & btn(kBtnRight)) || p.left.x > 16000 || key[SDL_SCANCODE_RIGHT]) n |= kRight;
    if ((p.buttons & btn(kBtnA)) || key[SDL_SCANCODE_RETURN]) n |= kChoose;
    if ((p.buttons & btn(kBtnB)) || key[SDL_SCANCODE_ESCAPE]) n |= kBack;
    return n;
}

// one line of at most `columns` characters; the font has no glyphs beyond Latin-1, so other characters become '?'
std::string line(const std::string& text, int columns) {
    std::string out;
    int n = 0;
    for (std::size_t i = 0; i < text.size() && n < columns; n++) {
        const auto c = static_cast<unsigned char>(text[i]);
        const std::size_t len = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
        if (c < 0x80 || c == 0xC2 || c == 0xC3) out.append(text, i, len);
        else out += '?';
        i += len;
    }
    return out;
}

void draw() {
    SDL_Surface* surface = SDL_CreateSurface(kWidth, kHeight, SDL_PIXELFORMAT_ABGR8888);
    SDL_Renderer* r = surface ? SDL_CreateSoftwareRenderer(surface) : nullptr;
    if (!r) { SDL_DestroySurface(surface); return; }
    auto color = [r](Uint8 red, Uint8 green, Uint8 blue) { SDL_SetRenderDrawColor(r, red, green, blue, 255); };
    auto text = [r](int x, int y, const std::string& s) { SDL_RenderDebugText(r, static_cast<float>(x), static_cast<float>(y), s.c_str()); };
    color(14, 20, 40);
    SDL_RenderClear(r);
    SDL_SetRenderScale(r, kScale, kScale);
    constexpr int kWide = (kColumns - 2 * kMargin) / 8;   // characters
    const SDL_FRect frame{1, 1, kColumns - 2, kLines - 2};
    color(90, 170, 255);
    SDL_RenderRect(r, &frame);
    int y = kMargin;
    text(kMargin, y, line(g_request.title, kWide));
    y += kRow + 4;
    color(190, 200, 220);
    for (std::size_t a = 0; a < g_request.header.size();) {
        const std::size_t b = std::min(g_request.header.find('\n', a), g_request.header.size());
        text(kMargin, y, line(g_request.header.substr(a, b - a), kWide));
        y += kRow;
        a = b + 1;
    }
    y += 6;
    const int rows = g_rows = std::max(1, (kLines - y - kRow - kMargin) / kRow);
    const int count = static_cast<int>(g_request.items.size());
    g_top = std::clamp(g_top, g_selected - rows + 1, g_selected);
    g_top = std::clamp(g_top, 0, std::max(0, count - rows));
    for (int i = g_top; i < count && i < g_top + rows; i++, y += kRow) {
        if (i == g_selected) {
            const SDL_FRect bar{kMargin - 4.f, y - 2.f, kColumns - 2.f * kMargin + 8, kRow};
            color(40, 110, 200);
            SDL_RenderFillRect(r, &bar);
        }
        color(255, 255, 255);
        text(kMargin, y, line(g_request.items[i], kWide));
    }
    color(150, 160, 185);
    text(kMargin, kLines - kMargin - 8, "Up/Down  L/R: page  A/Enter: OK  B/Esc: back");
    SDL_RenderPresent(r);
    {
        std::lock_guard lk(g_mu);
        g_pixels.resize(kWidth * kHeight);
        for (uint32_t row = 0; row < kHeight; row++)
            SDL_memcpy(&g_pixels[row * kWidth], static_cast<const uint8_t*>(surface->pixels) + row * surface->pitch, kWidth * 4);
        static uint64_t next = 0;
        g_version = ++next;
    }
    SDL_DestroyRenderer(r);
    SDL_DestroySurface(surface);
}

void close() {
    g_id = 0;
    std::lock_guard lk(g_mu);
    g_version = 0;
}

void silence(NpadInput& p) {
    p.buttons = 0;
    p.left = {};
    p.right = {};
}

}  // namespace

void start() {
    // With the prompt on, the runtime also hands its software keyboard here; apply() answers that with the game's own text.
    keyboard::enable_prompt(true);
}

void apply(NpadInput& p) {
    keyboard::Request typed;
    if (const uint64_t id = keyboard::pending(&typed)) keyboard::answer(id, true, typed.initial.empty() ? "Player" : typed.initial);

    choice::Request q;
    const uint64_t id = choice::pending(&q);
    if (!id) {
        if (g_id) close();   // withdrawn: the game stopped scanning
        if (g_swallow) {
            if (navigation(p) & (kChoose | kBack)) silence(p);
            else g_swallow = false;
        }
        return;
    }
    const uint32_t nav = navigation(p);
    const uint64_t now = SDL_GetTicks();
    if (id != g_id) {
        g_id = id;
        g_request = std::move(q);
        g_selected = g_top = 0;
        g_held = nav;   // what is down already is not a press
        draw();
    }
    uint32_t press = nav & ~g_held;
    if (press & kMoves) g_repeat_at = now + 400;
    else if ((nav & kMoves) && now >= g_repeat_at) { press |= nav & kMoves; g_repeat_at = now + 120; }
    g_held = nav;
    const int count = static_cast<int>(g_request.items.size());
    if (press & (kUp | kDown)) {
        g_selected = (g_selected + ((press & kDown) ? 1 : count - 1)) % count;
        draw();
    } else if (press & (kLeft | kRight)) {
        g_selected = std::clamp(g_selected + ((press & kRight) ? g_rows : -g_rows), 0, std::max(0, count - 1));
        draw();
    }
    if (press & (kChoose | kBack)) {
        choice::answer(id, (press & kChoose) ? g_selected : -1);
        close();
        g_swallow = true;
    }
    silence(p);
}

bool picture(std::vector<uint32_t>& pixels, uint64_t& version) {
    std::lock_guard lk(g_mu);
    if (!g_version) return false;
    if (version != g_version) {
        pixels = g_pixels;
        version = g_version;
    }
    return true;
}

}  // namespace smg::picker
