#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Build the game with the tools inside the AppImage: compile the lifted code with the bundled zig and link it against
the prebuilt libsmg_rt.so. Nothing has to be installed on the player's PC.

usage: build_bundled.py --toolchain DIR [--jobs N]     DIR holds zig/ and runtime/
"""
import argparse
import hashlib
import os
import re
import shutil
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
# smg/CMakeLists.txt's LIFT_FLAGS; -fPIC because the result is a position independent executable
FLAGS = ['-std=c++20', '-O1', '-w', '-fno-exceptions', '-fno-rtti', '-fno-strict-aliasing', '-ffp-contract=off',
         '-fno-math-errno', '-fno-threadsafe-statics', '-mcx16', '-msse4.2', '-mpopcnt', '-mavx', '-mfma', '-fPIC',
         '-DNX_INLINE_INDIRECT=1']
TARGET = 'x86_64-linux-gnu.2.17'   # the executable asks little of glibc; libsmg_rt.so carries what needs more
MODULES = ['rtld', 'main', 'subsdk0', 'subsdk2', 'sdk']


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--toolchain', required=True)
    ap.add_argument('--jobs', type=int, default=max(1, min(os.cpu_count() or 4, mem_jobs())))
    a = ap.parse_args()
    zig = os.path.join(a.toolchain, 'zig', 'zig')
    rt = os.path.join(a.toolchain, 'runtime')
    with open(os.path.join(rt, 'SMG_BUILD_STAMP'), encoding='utf-8') as f:
        stamp = f.read().strip()
    build = os.path.join(REPO, 'smg', 'build')
    obj = os.path.join(build, 'obj')
    out = os.path.join(build, 'cmake')   # where a CMake build puts smg_boot: the launcher looks there
    inc = os.path.join(REPO, 'third_party', 'fefw-recomp', 'recomp', 'include')
    os.makedirs(out, exist_ok=True)
    env = dict(os.environ, ZIG_GLOBAL_CACHE_DIR=os.path.join(build, 'zig-cache'), ZIG_LOCAL_CACHE_DIR=os.path.join(build, 'zig-cache'))
    base = [zig, 'c++', '-target', TARGET]
    flags = FLAGS + ['-I', inc]

    jobs = []
    for m in MODULES:
        d = os.path.join(build, 'lift', m)
        srcs = sorted(n for n in os.listdir(d) if n.endswith('.cpp')) if os.path.isdir(d) else []
        if not srcs:
            sys.exit('no lifted sources in %s: run Set up from the start' % d)
        jobs += [(os.path.join(d, n), os.path.join(obj, m, n[:-4] + '.o'), ['-I', d]) for n in srcs]
    stub = os.path.join(REPO, 'smg', 'src', 'smg_stub.cpp')
    with open(os.path.join(build, 'lift', 'main', 'build.id'), encoding='utf-8') as f:
        lifted = f.read().strip()
    jobs.append((stub, os.path.join(obj, 'stub.o'), ['-DSMG_BUILD_STAMP="%s"' % stamp, '-DSMG_LIFTED_MAIN="%s"' % lifted]))

    # objects are reused only if compiled from the same source with the same compiler, flags and headers
    common = hashlib.sha256((stamp + ' '.join(FLAGS) + TARGET).encode())
    for name in sorted(os.listdir(os.path.join(inc, 'nxrecomp'))):
        with open(os.path.join(inc, 'nxrecomp', name), 'rb') as f:
            common.update(f.read())

    done = [0]

    def compile_one(job):
        src, o, extra = job
        with open(src, 'rb') as f:
            want = common.copy()
            want.update(' '.join(extra).encode())
            want.update(f.read())
        want = want.hexdigest()
        os.makedirs(os.path.dirname(o), exist_ok=True)
        if not (os.path.isfile(o) and os.path.isfile(o + '.id') and open(o + '.id').read() == want):
            p = subprocess.run(base + flags + extra + ['-c', src, '-o', o + '.tmp'], env=env, capture_output=True, text=True)
            if p.returncode:
                sys.stderr.write(p.stderr[:4000])
                raise RuntimeError('%s did not compile' % os.path.basename(src))
            os.replace(o + '.tmp', o)
            with open(o + '.id', 'w') as f:
                f.write(want)
        done[0] += 1
        print('[%d/%d] %s' % (done[0], len(jobs), os.path.basename(src)), flush=True)

    with ThreadPoolExecutor(a.jobs) as pool:
        try:
            list(pool.map(compile_one, jobs))
        except RuntimeError as e:
            pool.shutdown(cancel_futures=True)
            sys.exit(str(e))

    # the runtime and its libraries go beside the executable (RUNPATH $ORIGIN): the game runs without the AppImage mounted
    for name in os.listdir(rt):
        if '.so' in name:
            shutil.copy2(os.path.join(rt, name), os.path.join(out, name + '.new'))
            os.replace(os.path.join(out, name + '.new'), os.path.join(out, name))
    exe = os.path.join(out, 'smg_boot')
    print('linking', flush=True)
    subprocess.run(base + ['-o', exe + '.new'] + [o for _, o, _ in jobs] + ['-L', out, '-lsmg_rt', '-Wl,-rpath,$ORIGIN', '-s'],
                   env=env, check=True)
    ldd = shutil.which('ldd')
    if ldd:   # the linker does not reliably report what the loader would miss at start
        p = subprocess.run([ldd, '-r', exe + '.new'], capture_output=True, text=True)
        missing = re.findall(r'undefined symbol: (\S+)|(\S+) => not found', p.stdout + p.stderr)
        if missing:
            os.remove(exe + '.new')
            sys.exit('this AppImage\'s runtime does not fit this system: ' + ', '.join(sorted({a or b for a, b in missing})[:5]))
    os.replace(exe + '.new', exe)
    print('built', exe, flush=True)


def mem_jobs():
    """One compiler per 1.5 GB of free memory: the largest lifted files take that much."""
    try:
        with open('/proc/meminfo') as f:
            for line in f:
                if line.startswith('MemAvailable:'):
                    return int(line.split()[1]) // 1500000
    except OSError:
        pass
    return 4


if __name__ == '__main__':
    main()
