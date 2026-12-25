// SPDX-License-Identifier: GPL-3.0-or-later
// main() and the table of lifted modules: the only file that refers to them. In the console loader's order, rtld (the
// entry) first.
#include <cstdio>
#include <cstring>
#include <iterator>

#include "smg_modules.h"

#ifndef SMG_LIFTED_MAIN
#define SMG_LIFTED_MAIN ""
#endif

#define SMG_MODULES(X) X(rtld) X(main) X(subsdk0) X(subsdk2) X(sdk)
#define SMG_DECL(n) extern const NxModule nxmod_##n; extern const uint32_t nxmod_##n##_abi;
extern "C" {
SMG_MODULES(SMG_DECL)
}

#define SMG_ENTRY(n) {#n, &nxmod_##n, &nxmod_##n##_abi, std::strcmp(#n, "main") ? nullptr : SMG_LIFTED_MAIN},
static const SmgModule kModules[] = { SMG_MODULES(SMG_ENTRY) };

int main(int argc, char** argv) {
    if (std::strcmp(smg_rt_build_stamp(), SMG_BUILD_STAMP)) {
        std::fprintf(stderr, "smg_boot (%s) and libsmg_rt.so (%s) are from different builds: run Set up again\n",
                     SMG_BUILD_STAMP, smg_rt_build_stamp());
        return 3;
    }
    return smg_rt_main(argc, argv, kModules, static_cast<int>(std::size(kModules)));
}
