// SPDX-License-Identifier: GPL-3.0-or-later
// The functions of `main`'s libpng and zlib that are replaced. png_read_filter_row_{avg,paeth}{3,4}_neon are each
// (png_row_info* x0, row x1, row above x2) with nothing returned; the row's length in bytes is at x0 + 8. crc32_z and
// adler32_z are (checksum so far x0, data x1, length x2) with the new checksum in x0; the game's crc32 uses an ARM
// instruction that the translated code has to work out bit by bit. inflate_fast is zlib 1.3.1's own (inflate_fast.c).
//
// The addresses are the hook points, listed again in sites/sites-main-*.txt (the lifter only compiles hooks in where a
// site is listed).
#include "png.h"

#include <cstdint>
#include <cstring>

#include <nxrecomp/ctx.h>

#include "checksum.h"
#include "nxrt/hooks.h"
#include "png_ahead.h"
#include "png_filter.h"

// zlib's header is for C; only the stream is passed through here
struct z_stream_s;
extern "C" void z_inflate_fast(z_stream_s* strm, unsigned start);

namespace smg::png {
namespace {

template <class T>
T* at(uint64_t address) {
    return reinterpret_cast<T*>(static_cast<uintptr_t>(address));
}

using Unfilter = void (*)(uint8_t*, const uint8_t*, size_t);
template <Unfilter F>
int row_filter(Ctx* c, uint64_t, void*) {
    uint64_t bytes;
    std::memcpy(&bytes, at<const void>(c->x[0] + 8), sizeof bytes);
    F(at<uint8_t>(c->x[1]), at<const uint8_t>(c->x[2]), bytes);
    return 1;   // the whole function is done
}

// No data asks for the checksum's starting value.
int crc32(Ctx* c, uint64_t, void*) {
    c->x[0] = c->x[1] ? checksum::crc32(static_cast<uint32_t>(c->x[0]), at<const uint8_t>(c->x[1]), c->x[2]) : 0;
    return 1;
}
int adler32(Ctx* c, uint64_t, void*) {
    c->x[0] = c->x[1] ? checksum::adler32(static_cast<uint32_t>(c->x[0]), at<const uint8_t>(c->x[1]), c->x[2]) : 1;
    return 1;
}

// inflate_fast(strm x0, start x1), the loop in which zlib spends its time; it returns nothing
int inflate_loop(Ctx* c, uint64_t, void*) {
    z_inflate_fast(at<z_stream_s>(c->x[0]), static_cast<unsigned>(c->x[1]));
    return 1;
}

struct Point {
    uint64_t v100, v120, v131;
    nxrt::SiteHookFn hook;
};
constexpr Point kPoints[] = {
    {0x7100558200, 0x710055ec30, 0x710055fe60, row_filter<unfilter_average<3>>},
    {0x7100558290, 0x710055ecc0, 0x710055fef0, row_filter<unfilter_average<4>>},
    {0x71005582e0, 0x710055ed10, 0x710055ff40, row_filter<unfilter_paeth<3>>},
    {0x7100558450, 0x710055ee80, 0x71005600b0, row_filter<unfilter_paeth<4>>},
    {0x710055c590, 0x7100562fc0, 0x71005641f0, crc32},
    {0x71005601a0, 0x7100566bd0, 0x7100567e00, adler32},
    {0x7100564ee0, 0x710056b910, 0x710056cb40, inflate_loop},
    {0x71001895f0, 0x7100187ca0, 0x7100188620, probe_job},
    {0x7100189840, 0x7100187ef0, 0x7100188870, decode_picture},
};

}  // namespace

void install(const char* version) {
    const bool v100 = !std::strcmp(version, "1.0.0"), v120 = !std::strcmp(version, "1.2.0");
    for (const Point& p : kPoints) nxrt::hook_add_entry(v100 ? p.v100 : v120 ? p.v120 : p.v131, p.hook);
}

}  // namespace smg::png
