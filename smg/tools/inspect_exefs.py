#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Report what an extracted ExeFS (and optionally romfs) contains, and whether static recompilation can apply.

Reads only; decrypts nothing.  usage: inspect_exefs.py <exefs> [--romfs DIR] [--any-title]
"""
import argparse
import collections
import os
import re
import struct
import sys

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(REPO, 'third_party', 'nxrecomp', 'recomp'))
sys.path.insert(0, os.path.join(REPO, 'smg', 'recomp'))
from nxrecomp.nso import nso_info       # noqa: E402
from config import Config, present_modules  # noqa: E402

# mangled-name / string fragments that decide the porting route
MARKERS = [(b'_ZN2nn3jit', 'nn::jit - creates code at run time; static lifting will not cover that code'),
           (b'_ZN2nn2ro10LoadModule', 'nn::ro::LoadModule - may load NRO modules at run time; check romfs'),
           (b'nvnBootstrapLoader', 'NVN graphics - the path the runtime replays'),
           (b'vkCreateInstance', 'Vulkan - the runtime has no guest Vulkan layer'),
           (b'eglGetDisplay', 'EGL/OpenGL - the runtime has no guest GL layer')]


def program_id(npdm):
    if npdm[:4] != b'META':
        return None
    aci = struct.unpack_from('<I', npdm, 0x70)[0]
    return '%016X' % struct.unpack_from('<Q', npdm, aci + 0x10)[0]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('exefs')
    ap.add_argument('--romfs')
    ap.add_argument('--any-title', action='store_true', help='do not require the Galaxy title id (for testing)')
    a = ap.parse_args()
    mods = present_modules(a.exefs)
    if not any(n == 'main' for n, _ in mods):
        sys.exit('no `main` in %s - this needs the extracted (decrypted) ExeFS, not an NSP' % a.exefs)
    npdm = os.path.join(a.exefs, 'main.npdm')
    if os.path.isfile(npdm):
        with open(npdm, 'rb') as f:
            pid = program_id(f.read())
        print('title id:', pid)
        if pid != Config.title_id and not a.any_title:
            sys.exit('this is not title %s' % Config.title_id)
    elif not a.any_title:
        sys.exit('main.npdm is missing, the title cannot be checked')
    for name, base in mods:
        with open(os.path.join(a.exefs, name), 'rb') as f:
            info = nso_info(f.read())
        blob = b''.join(s['data'] for s in info['segments'])
        print('\n%-8s base %#x  text %.2f MB  build id %s  hashes %s'
              % (name, base, info['segments'][0]['size'] / 1e6, info['build_id'][:40].upper(),
                 'ok' if all(s['sha_ok'] for s in info['segments']) else 'BAD'))
        for v in sorted(set(re.findall(rb'SDK MW\+[ -~]+', blob))):
            print('   ', v.decode())
        # the SDK module exports every API, so a name in it says nothing about what the game uses
        for needle, meaning in MARKERS if name not in ('sdk', 'rtld') else ():
            if needle in blob:
                print('    !', meaning)
    if a.romfs:
        ext = collections.Counter()
        code = []
        for root, _, files in os.walk(a.romfs):
            for fn in files:
                path = os.path.join(root, fn)
                ext[os.path.splitext(fn)[1].lower()] += 1
                with open(path, 'rb') as f:
                    head = f.read(0x14)
                if head[:4] in (b'NSO0', b'\x7fELF') or head[0x10:0x14] == b'NRO0' or fn.lower().endswith(('.dol', '.rel')):
                    code.append(os.path.relpath(path, a.romfs))
        print('\nromfs extensions:', ', '.join('%s x%d' % (k or '(none)', v) for k, v in ext.most_common(20)))
        print('executable-looking files in romfs:', len(code))
        for c in code[:30]:
            print('   ', c)


if __name__ == '__main__':
    main()
