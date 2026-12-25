# Launcher

A Tauri 2 program: a Vite page in `src/` (English and German) and a Rust backend in `src-tauri/`. Needs Node.js, Rust and the WebKitGTK 4.1 development package.

    cd launcher
    npm ci
    npm run tauri build -- --no-bundle     # then run src-tauri/target/release/smg-launcher
    npm run tauri dev                      # while working on it
    cargo test --manifest-path src-tauri/Cargo.toml   # after `npm run build`

Pages: Play (start, record a report, import a save, add to Steam), Setup (choose the dump or a `.nup`, build), Settings (language, minimise, Discord, diagnostics) and About (updates, report, project page).

## Releases

Pushing a tag `vX.Y.Z` builds `SMG-launcher-X.Y.Z-linux-x86_64.AppImage` and publishes it (`.github/workflows/release.yml`). The tag is the version. The AppImage is self-contained: zig, a Python with the recompiler's packages, the recompiler and the prebuilt runtime travel in it (`usr/share/smg-recomp/toolchain`, used in place), so Set up there is only "lift, compile". Locally: `tools/release/build-appimage.sh --container` (podman; from HEAD, `--worktree` for a test build of uncommitted files), then `tools/release/build-appimage.sh --smoke <file>` tests it in containers without a compiler; with `SMG_SMOKE_EXEFS=<dump>/exefs` it sets up the real game there. `SMG_UPDATE_REPO=owner/name` at build time makes the launcher follow another repository; CI sets it to the one it runs in.

## Updates

The updater looks at the newest release of that repository. An AppImage downloads the release's AppImage, checks its SHA-256 and replaces itself. A git checkout fast-forwards to the release's tag, and changes nothing if you have uncommitted changes or commits of your own.

It works on the checkout it was built from; `SMG_REPO=<path>` points it at another one, and `SMG_PLAY=1` starts the game without the window. Settings are in `~/.config/SMGRecomp/launcher.json`, the build log in `work/launcher-setup.log`, the game runs in `smg/build/run`, and a `.nup` is unpacked into `smg/game/unpacked`.

`icon/make_icon.py` draws the icon.
