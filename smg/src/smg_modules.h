// SPDX-License-Identifier: GPL-3.0-or-later
// The one boundary between the two halves of the game: the lifted modules (compiled on the player's PC, smg_stub.cpp)
// and everything else (smg_boot.cpp and the runtime, which a release ships prebuilt as libsmg_rt.so). Plain C on purpose:
// the two halves may be built by different compilers with different C++ libraries.
#pragma once
#include <nxrecomp/ctx.h>

typedef struct SmgModule {
    const char* file;
    const NxModule* nx;
    const uint32_t* abi;
    const char* build;   // main: the build id it was lifted from, "" if unknown; null for the others
} SmgModule;

#ifndef SMG_BUILD_STAMP
#define SMG_BUILD_STAMP "source"
#endif

extern "C" const char* smg_rt_build_stamp(void);
extern "C" int smg_rt_main(int argc, char** argv, const SmgModule* modules, int count);
