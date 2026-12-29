#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Pack what the last run said into one zip for a bug report: work/reports/report-<time>.zip.

The home folder is written as ~ and the user's name is removed from the texts. The save file goes in as it is, so the
problem can be reproduced (the launcher's "Import save files" takes it from the unpacked zip). No game data goes in.
Prints the zip's path.

    python3 smg/tools/report.py [--exit-code N] [--save DIR]
"""
import argparse
import datetime
import glob
import os
import platform
import re
import subprocess
import zipfile

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
FILES = ('smg/build/run/smg_boot.log', 'smg/build/run/output.txt', 'smg/build/run/vk_trace.txt', 'work/launcher-setup.log',
         'smg/build/cmake/smg_boot_crash.txt')
LIMIT = 8 << 20   # of each file, its end


def command(*args):
    try:
        return subprocess.run(args, capture_output=True, text=True, timeout=30).stdout.strip() or '(nothing)'
    except (OSError, subprocess.TimeoutExpired) as e:
        return '(%s)' % e


def scrub(text):
    home = os.path.expanduser('~')
    text = text.replace(os.path.realpath(home), '~').replace(home, '~')
    user = os.path.basename(home)
    return re.sub(r'\b%s\b' % re.escape(user), '<user>', text) if user else text


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--exit-code')
    data = os.environ.get('XDG_DATA_HOME') or os.path.expanduser('~/.local/share')
    ap.add_argument('--save', default=os.path.join(data, 'SMGRecomp', 'save'))
    a = ap.parse_args()
    stamp = os.path.join(REPO, 'PAYLOAD-VERSION')
    if os.path.isfile(stamp):
        with open(stamp, encoding='utf-8') as f:
            version = 'AppImage ' + f.read().strip()
    else:
        version = command('git', '-C', REPO, 'describe', '--always', '--dirty')
    system = '\n'.join([
        'version: ' + version,
        'game exit code: ' + (a.exit_code or 'unknown'),
        'system: ' + platform.platform(),
        'session: ' + os.environ.get('XDG_SESSION_TYPE', '?'),
        'gpu: ' + command('nvidia-smi', '--query-gpu=name,driver_version', '--format=csv,noheader'),
        'vulkan:\n' + command('vulkaninfo', '--summary'),
        # the lines the kernel writes when the GPU driver faults
        'kernel:\n' + '\n'.join(l for l in command('journalctl', '-k', '-b', '--no-pager', '-o', 'short-monotonic').splitlines()
                                if re.search(r'Xid|amdgpu.*(fault|reset|timeout)|GPU HANG', l))[-4000:],
    ])
    out = os.path.join(REPO, 'work', 'reports')
    os.makedirs(out, exist_ok=True)
    path = os.path.join(out, 'report-%s.zip' % datetime.datetime.now().strftime('%Y%m%d-%H%M%S'))
    with zipfile.ZipFile(path, 'w', zipfile.ZIP_DEFLATED) as z:
        z.writestr('system.txt', scrub(system) + '\n')
        for rel in FILES:
            source = os.path.join(REPO, rel)
            if not os.path.isfile(source):
                continue
            with open(source, 'rb') as f:
                f.seek(max(0, os.path.getsize(source) - LIMIT))
                text = f.read().decode('utf-8', 'replace')
                if rel.endswith('vk_trace.txt'):  # a ring: each line starts with its number
                    text = ''.join(sorted(l for l in text.replace('\0', '').splitlines(True)))
                z.writestr(os.path.basename(rel), scrub(text))
        # one per user; the folders *.work.* are the runtime's copies while a game runs
        saves = sorted(s for s in glob.glob(os.path.join(glob.escape(a.save), 'account', '*', 'MarioGalaxy', 'GameData.bin'))
                       if '.work.' not in os.path.relpath(s, a.save))
        for i, source in enumerate(saves):
            folder = 'save' if len(saves) == 1 else 'save/%d' % (i + 1)   # no account id in the name
            z.write(source, folder + '/MarioGalaxy/GameData.bin')
    print(path)


if __name__ == '__main__':
    main()
