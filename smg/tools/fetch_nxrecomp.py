#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Fetch the recompiler into third_party/nxrecomp, as pinned in nxrecomp.lock.json. Does nothing if it is there."""
import hashlib
import json
import os
import sys
import tarfile
import urllib.request

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))


def main():
    with open(os.path.join(REPO, 'smg', 'tools', 'nxrecomp.lock.json'), encoding='utf-8') as f:
        spec = json.load(f)
    dest = os.path.join(REPO, spec['dest'])
    if os.path.isdir(os.path.join(dest, 'recomp', 'nxrecomp')):
        print('nxrecomp is already in place')
        return
    cache = os.path.join(REPO, 'work', spec['url'].rsplit('/', 1)[-1])
    os.makedirs(os.path.dirname(cache), exist_ok=True)
    if not os.path.isfile(cache):
        print('downloading', spec['url'], flush=True)
        urllib.request.urlretrieve(spec['url'], cache)
    with open(cache, 'rb') as f:
        got = hashlib.sha256(f.read()).hexdigest()
    if got != spec['sha256']:
        os.remove(cache)
        sys.exit('sha256 mismatch: %s, expected %s' % (got, spec['sha256']))
    with tarfile.open(cache, 'r:gz') as tar:
        members = tar.getmembers()
        tops = {m.name.split('/')[0] for m in members}
        if len(tops) == 1:   # one folder around everything: drop it
            members = [m for m in members if '/' in m.name]
            for m in members:
                m.name = m.name.split('/', 1)[1]
        tar.extractall(dest, members=members, filter='data')
    print('unpacked into', spec['dest'])


if __name__ == '__main__':
    main()
