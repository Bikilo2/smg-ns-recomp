#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Lift every module of the Super Mario Galaxy ExeFS to C++ with nxrecomp.

usage: lift.py [<exefs>] [--out DIR] [--only main,sdk] [--jobs N]
"""
import argparse
import os
import shutil
import subprocess
import sys

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
NX = os.path.join(REPO, 'third_party', 'nxrecomp', 'recomp')
sys.path.insert(0, os.path.join(REPO, 'smg', 'recomp'))
sys.path.insert(0, NX)
from config import present_modules  # noqa: E402


# the builds of `main` there are sites for: the first four bytes of the build id
VERSIONS = {'74F82F46': '1.0.0', '0B4724E2': '1.2.0', '9D08CADC': '1.3.1'}


def build_id(path):
    with open(path, 'rb') as f:
        f.seek(0x40)
        return f.read(20).hex().upper()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('exefs', nargs='?', default=os.path.join(REPO, 'smg', 'game', 'exefs'))
    ap.add_argument('--out', default=os.path.join(REPO, 'smg', 'build', 'lift'))
    ap.add_argument('--only')
    ap.add_argument('--jobs', type=int, default=os.cpu_count() or 4)
    a = ap.parse_args()
    exefs = os.path.abspath(a.exefs)
    mods = present_modules(exefs)
    if not any(n == 'main' for n, _ in mods):
        sys.exit('no `main` in %s' % exefs)
    ident = build_id(os.path.join(exefs, 'main'))
    if ident[:8] not in VERSIONS:
        sys.exit('this `main` (build id %s) is not a supported version: %s' % (ident, ', '.join(VERSIONS.values())))
    print('== Super Mario Galaxy', VERSIONS[ident[:8]], flush=True)
    # by default without the GPU drivers (subsdk3 OpenGL, subsdk4 Vulkan) and glslc (subsdk1): `main` calls Vulkan, which
    # the host is to provide. The module index still counts every file, so it stays the same when one is added.
    only = a.only.split(',') if a.only else [n for n, _ in mods if n not in ('subsdk1', 'subsdk3', 'subsdk4')]
    unknown = set(only) - {n for n, _ in mods}
    if unknown:
        sys.exit('not in the ExeFS: ' + ', '.join(sorted(unknown)))
    # nxrecomp loads game configs from its own games/ directory (third_party/nxrecomp is not tracked)
    dst = os.path.join(NX, 'games', 'smg')
    os.makedirs(dst, exist_ok=True)
    shutil.copy(os.path.join(REPO, 'smg', 'recomp', 'config.py'), dst)
    env = dict(os.environ, SMG_EXEFS=exefs, PYTHONPATH=NX)
    for index, (name, base) in enumerate(mods):
        if name not in only:
            continue
        out = os.path.join(os.path.abspath(a.out), name)
        if name == 'main':
            # which build the lifted sources are of; another one's files would be compiled in with them
            mark = os.path.join(out, 'build.id')
            if not os.path.isfile(mark) or open(mark).read() != ident:
                shutil.rmtree(out, ignore_errors=True)
        cmd = [sys.executable, '-m', 'nxrecomp', 'lift', os.path.join(exefs, name), out,
               '--game', 'smg', '--name', name, '--base', hex(base), '--index', str(index), '--jobs', str(a.jobs)]
        suffix = name + ('-' + ident[:8] if name == 'main' else '')
        sites = os.path.join(REPO, 'smg', 'sites', 'sites-%s.txt' % suffix)
        if os.path.isfile(sites):
            cmd += ['--sites', sites]
        print('== lift', name, flush=True)
        subprocess.run(cmd, check=True, env=env, cwd=NX)
        if name == 'main':
            with open(os.path.join(out, 'build.id'), 'w') as f:
                f.write(ident)


if __name__ == '__main__':
    main()
