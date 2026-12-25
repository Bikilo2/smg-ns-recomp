#!/usr/bin/env python3
"""Check the rules that must not break: nothing private is tracked, no game data, no non-ASCII build inputs.

    python tools/ci/check_invariants.py            # everything
    python tools/ci/check_invariants.py --hook     # only the checks that must pass before a commit

Exit code 0 when every check passes. Run it before committing and after pulling; the CI runs the same
checks that can run without the game files.
"""
import os
import re
import subprocess
import sys

# Paths that must never be tracked. work/ is scratch, smg/game the player's own dump, smg/build the build output
# (lifted game code).
PRIVATE_PREFIXES = ("docs/internal/", "work/", "smg/game/", "smg/build/", "third_party/nxrecomp/")

GAME_EXTENSIONS = (
    ".nsp", ".xci", ".nca", ".nup", ".ard", ".arh", ".nro", ".nso",
    ".kef", ".kips", ".keys", ".pack",
)

# The lifter reads the site tables with the system locale encoding, so they stay ASCII.
# The tables carry addresses only. A "patch" line rewrites an instruction word of the game and is therefore the
# game's own code.
SITES_GLOB = "smg/sites/"


def tracked():
    out = subprocess.run(["git", "ls-files"], capture_output=True, text=True, check=True).stdout
    return [line for line in out.splitlines() if line]


def check_private_not_tracked(files):
    bad = [f for f in files if f.startswith(PRIVATE_PREFIXES)]
    return (not bad, bad)


def check_game_data(files):
    bad = []
    for f in files:
        low = f.lower()
        if low.endswith(GAME_EXTENSIONS) or "/romfs/" in low or low.endswith("/main.npdm"):
            bad.append(f)
    return (not bad, bad)


def check_no_extension_exefs(files):
    """The ExeFS modules have no extension, so the list above cannot see them."""
    names = {"main", "sdk", "subsdk0", "subsdk1", "subsdk2", "subsdk3", "rtld"}
    bad = [f for f in files if f.startswith("smg/") and f.rsplit("/", 1)[-1] in names]
    return (not bad, bad)


def check_sites_have_no_game_bytes(files):
    """A "patch" line carries an instruction word of the game."""
    bad = []
    for f in files:
        if not (f.startswith(SITES_GLOB) and f.endswith(".txt")) or not os.path.exists(f):
            continue
        with open(f, "r", encoding="utf-8", errors="replace") as fh:
            for n, line in enumerate(fh, 1):
                if line.lstrip().startswith("patch"):
                    bad.append("%s:%d: %s" % (f, n, line.strip()[:90]))
    return (not bad, bad)


def check_ascii_inputs(files):
    bad = []
    for f in files:
        if f.startswith(SITES_GLOB) and f.endswith(".txt") and os.path.exists(f):
            with open(f, "rb") as fh:
                if any(b > 127 for b in fh.read()):
                    bad.append(f)
    return (not bad, bad)


# The checkout has one shape. A new top-level entry is a decision, not something a script leaves behind:
# build outputs, logs and scratch have their own trees outside the checkout, linked in when needed.
TOP_LEVEL_DIRS = {".github", "launcher", "licenses", "smg", "third_party", "tools"}
TOP_LEVEL_FILES = {
    ".editorconfig", ".gitattributes", ".gitignore", "AGENTS.md", "CONTRIBUTING.md", "LICENSE",
    "LICENSE.nxnative.MIT", "README.md", "README.de.md", "SECURITY.md", "THIRD_PARTY_NOTICES.md",
}


def check_no_hidden_trees(files):
    """An ignore rule must not swallow a source tree: "build/" once hid everything under tools/build."""
    bad = []
    for d in sorted(TOP_LEVEL_DIRS):
        r = subprocess.run(["git", "check-ignore", "-q", d + "/.layout-probe"], capture_output=True)
        if r.returncode == 0:
            bad.append(d + "/")
    return (not bad, bad)


def check_top_level(files):
    """Only the known trees and files sit at the root."""
    bad = set()
    for f in files:
        top = f.split("/")[0]
        if "/" in f:
            if top not in TOP_LEVEL_DIRS:
                bad.add(top + "/")
        elif top not in TOP_LEVEL_FILES:
            bad.add(top)
    return (not bad, sorted(bad))


PRIVATE_TEXT_EXEMPT = {
    ".github/workflows/ci.yml",
    "tools/ci/check_invariants.py",
}
PRIVATE_PATH_PATTERNS = [
    ("user profile path", re.compile(r"[A-Za-z]:[\\/]Users[\\/][A-Za-z0-9._-]+")),
    ("home directory path", re.compile(r"/home/(?!runner/)[A-Za-z0-9._-]+/")),
]


def find_private_path_leaks(rel_path, text):
    """Return a list of '<rel_path>:<line>: <reason>' matches for private path leaks."""
    norm = rel_path.replace("\\", "/").lstrip("./")
    if norm in PRIVATE_TEXT_EXEMPT or norm.startswith("third_party/"):
        return []
    hits = []
    for lineno, line in enumerate(text.splitlines(), 1):
        for label, pat in PRIVATE_PATH_PATTERNS:
            if pat.search(line):
                hits.append("%s:%d: %s (%s)" % (norm, lineno, label, line.strip()[:90]))
    return hits


def check_no_personal_or_maintainer_paths(files):
    bad = []
    for f in files:
        norm = f.replace("\\", "/")
        if norm in PRIVATE_TEXT_EXEMPT or norm.startswith("third_party/") or not os.path.isfile(f):
            continue
        with open(f, "rb") as fh:
            raw = fh.read()
        if b"\x00" in raw:
            continue
        text = raw.decode("utf-8", errors="replace")
        bad.extend(find_private_path_leaks(norm, text))
    return (not bad, bad)


CHECKS = [
    ("nothing private is tracked", check_private_not_tracked),
    ("no game data is tracked", check_game_data),
    ("no ExeFS module is tracked", check_no_extension_exefs),
    ("shipped hook tables carry no game bytes", check_sites_have_no_game_bytes),
    ("no personal or maintainer paths", check_no_personal_or_maintainer_paths),
    ("the root has one known shape", check_top_level),
    ("no source tree is ignored", check_no_hidden_trees),
]

HOOK_CHECKS = CHECKS  # the fast ones are also the critical ones

FULL_ONLY = [
    ("hook tables are ASCII", check_ascii_inputs),
]


def main():
    hook = "--hook" in sys.argv
    files = tracked()
    checks = HOOK_CHECKS if hook else CHECKS + FULL_ONLY
    failed = 0
    for name, fn in checks:
        ok, detail = fn(files)
        print(("  ok    " if ok else "  FAIL  ") + name)
        if not ok:
            failed += 1
            for d in detail[:20]:
                print("          " + str(d))
            if len(detail) > 20:
                print("          ... and %d more" % (len(detail) - 20))
    if failed:
        print("\n%d check(s) failed" % failed)
        return 1
    print("\nall invariants hold (%d tracked files)" % len(files))
    return 0


if __name__ == "__main__":
    sys.exit(main())
