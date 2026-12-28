// SPDX-License-Identifier: GPL-3.0-or-later
// The functions of libpng in `main` that are replaced: png_read_filter_row_paeth3_neon and paeth4_neon. Each is
// (png_row_info* x0, row x1, row above x2) with nothing returned; the row's length in bytes is at x0 + 8.
//
// The addresses are the hook points, listed again in sites/sites-main-*.txt (the lifter only compiles hooks in where a
// site is listed).
#include "png.h"

#include <cstdint>
#include <cstring>

#include <nxrecomp/ctx.h>

#include "nxrt/hooks.h"
#include "png_filter.h"

namespace smg::png {
namespace {

template <int Bpp>
int paeth(Ctx* c, uint64_t, void*) {
    uint64_t bytes;
    std::memcpy(&bytes, reinterpret_cast<const void*>(static_cast<uintptr_t>(c->x[0] + 8)), sizeof bytes);
    unfilter_paeth<Bpp>(reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(c->x[1])),
                        reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(c->x[2])), bytes);
    return 1;   // the whole function is done
}

struct Point {
    uint64_t v100, v120, v131;
    nxrt::SiteHookFn hook;
};
constexpr Point kPoints[] = {
    {0x71005582e0, 0x710055ed10, 0x710055ff40, paeth<3>},
    {0x7100558450, 0x710055ee80, 0x71005600b0, paeth<4>},
};

}  // namespace

void install(const char* version) {
    const bool v100 = !std::strcmp(version, "1.0.0"), v120 = !std::strcmp(version, "1.2.0");
    for (const Point& p : kPoints) nxrt::hook_add_entry(v100 ? p.v100 : v120 ? p.v120 : p.v131, p.hook);
}

}  // namespace smg::png
