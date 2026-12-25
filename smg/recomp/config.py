# SPDX-License-Identifier: GPL-3.0-or-later
"""Per-game configuration of Super Mario Galaxy (title 010099C022B96000, v1.0.0, v1.2.0 and v1.3.1).

The module list is whatever the ExeFS holds (SMG_EXEFS), laid out at fixed bases. The hook addresses are per version, in
smg/sites/.
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
from nxrecomp.config import GameConfig, ModuleSpec          # noqa: E402

BASES = [('main', 0x7100000000), ('sdk', 0x7500000000), ('subsdk0', 0x7600000000), ('rtld', 0x7700000000)]
BASES += [('subsdk%d' % i, 0x7600000000 + i * 0x40000000) for i in range(1, 4)]
BASES += [('subsdk%d' % i, 0x7740000000 + (i - 4) * 0x40000000) for i in range(4, 7)]     # above rtld, below the heap


def present_modules(exefs):
    """(name, base) of every module file in the ExeFS; the position in the list is the module index."""
    extra = [n for n in ('subsdk7', 'subsdk8', 'subsdk9') if os.path.isfile(os.path.join(exefs, n))]
    if extra:
        raise ValueError('no guest address for %s below the heap' % ', '.join(extra))
    return [(n, b) for n, b in BASES if os.path.isfile(os.path.join(exefs, n))]


class Config(GameConfig):
    name = 'smg'
    title_id = '010099C022B96000'
    version = '1.0.0'   # nxrecomp wants one; the lifted build is told apart by its build id
    modules = [ModuleSpec(n, b, n) for n, b in present_modules(os.environ.get('SMG_EXEFS', ''))]
    overrides = {}
    # only the process entry: further rtld roots are offsets into one particular rtld
    extra_entries = {'rtld': [0x0]}
    patches = None
