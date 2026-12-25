# Working on this repository

## What this is

Static recompilation of *Super Mario Galaxy* (Switch, v1.0.0) to native Linux. The game's modules are lifted to C++ by nxrecomp (`third_party/nxrecomp`, git-ignored, fetched by `smg/tools/fetch_nxrecomp.py`) and linked against the runtime in `third_party/fefw-recomp`. [smg/README.md](smg/README.md) says how it works, what is measured and what is broken.

## Ground rules

1. **No game data, ever.** No modules, romfs, keys, lifted C++ or caches. `smg/game/` and `smg/build/` stay untracked.
2. `smg/sites/` holds addresses only. A `patch` line carries the game's own code.
3. A change under `third_party/fefw-recomp/` goes into its `MODIFICATIONS.md` (GPL-3.0).
4. `third_party/nxrecomp/` cannot be fetched from its upstream any more. The pinned archive is in `smg/tools/nxrecomp.lock.json`.

## Before committing

    python3 tools/ci/check_links.py
    python3 tools/ci/check_invariants.py

Commit messages and pull request text are public: no local paths.
