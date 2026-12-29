// SPDX-License-Identifier: GPL-3.0-or-later
// zlib's inflate_fast, built with Z_PREFIX (z_inflate_fast), so that it cannot take the place of a library's. It works on the game's own z_stream and
// inflate_state, which zlib 1.3.1 lays out alike for both processors (both are 64-bit and little-endian).
#include "../../third_party/zlib/inffast.c"

#include <stddef.h>
#include <stdlib.h>

_Static_assert(offsetof(struct inflate_state, lencode) == 0x68 && offsetof(struct inflate_state, sane) == 0x1be8,
               "not the layout the game's code has");

// inflate.c asks zutil.c for these, of which nothing else is needed
voidpf ZLIB_INTERNAL zcalloc(voidpf opaque, unsigned items, unsigned size) {
    (void)opaque;
    return calloc(items, size);
}

void ZLIB_INTERNAL zcfree(voidpf opaque, voidpf ptr) {
    (void)opaque;
    free(ptr);
}
