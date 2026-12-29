# Super Mario Galaxy recompilation (experimental, Linux)

**English** · [Deutsch](README.de.md)

*Super Mario Galaxy* for Nintendo Switch (`010099C022B96000`, v1.0.0, v1.2.0 or v1.3.1) as a native Linux program. The game's ARM64 modules are lifted to C++, compiled, and linked against the runtime in `third_party/fefw-recomp`. No emulator. The game calls Vulkan itself; a bridge forwards the calls to your driver.

> [!IMPORTANT]
> This repository contains no game code, game assets or keys, and nothing here decrypts anything. You need your own unpacked copy of the game, or a `.nup` of it. Everything derived from it is built on your PC and must not be shared.

## State

| Area | State |
|---|---|
| Tested on | One machine: NVIDIA RTX 4080, Fedora (KDE, Wayland) |
| Progress | Boots, films play as expected, and several levels have been played; the game has not been played through |
| Cutscenes | VP9 films decoded on the GPU (Vulkan Video, or NVDEC on NVIDIA), with libvpx on the CPU as fallback |
| Resolution | 1920x1080, 2560x1440, 3840x2160, or wider with more in view (2560x1080, 3440x1440, 3840x1600, 32:9), or automatic for the display, under **Settings → Graphics → Resolution** |
| Controls | First gamepad as player 1. Star pointer with the gamepad alone (click the right stick, see below) or with the mouse (left button A, right button ZR). Where the console tilts the controller to surf on a ray, the left stick steers. A controller with motion sensors (PlayStation, Switch Pro) uses them for pointing, tilting and shaking, as on the console (not tested yet). F11 switches full screen on and off, F3 the frame rate readout. In a window that is not 16:9 the picture gets black bars |

### Playing with a gamepad only

The game needs its star pointer, already to choose a save file. **Click the right stick** to switch that stick from the camera to the pointer, and click it again to get the camera back. While the stick points, **RB** is also A, **clicking the left stick** centres the pointer, and **RT** shoots star bits as before. Spin with X or Y.

### Language

The game follows the launcher's interface language (English or German). While none has been chosen, it follows the system's language.

### Mods (experimental)

Mod support is experimental: not every mod converts or runs.

A mod is a folder in `~/.local/share/SMGRecomp/mods/` (**Open mods folder** on the launcher's Mods tab, where each mod can be switched off) that replaces game files: `<mod name>/romfs/` holds files under the same paths as in the game's `romfs/`. Mods apply at the next start. With two mods changing one file, the folder that comes first in the alphabet wins. No mods come with this project.

**Import Riivolution mod (zip)** on that tab converts a mod made for the Wii game, straight from the zip, using your own dump for comparison. Models, voices, sounds and music are converted. Text, textures outside models, animations and new files are not; the launcher lists what it left out. Code patches have no effect, and where a mod offers choices the first is taken. Without the launcher: `smg/tools/import_mod.py <mod.zip> --romfs <dump>/romfs --out <mods folder>`.

### Save backups

**Back up save** on the Play page keeps a dated copy of the save as it is now; **Restore backup** puts one back and keeps the save it replaces. Under **Settings → Saves** the game can also copy the save every few minutes while it runs and keep the last few copies.

### amiibo

The game can scan a `.bin` dump of your own amiibo (NTAG215; 532, 540 or 572 bytes). Choose it under **Settings > amiibo** in the launcher, or put it into `~/.local/share/SMGRecomp/amiibo/`. Then use the amiibo button in the game's pause menu. A single file is scanned directly. With several files (subfolders work too) the game shows a list: D-pad or left stick to select (left and right turn a page), A to choose, B to go back, or the arrow keys, Enter and Esc. Reading a physical figure is not supported, and no dumps come with this project.

### Game version

**Setup** shows which version it found in the files you chose (1.0.0, 1.2.0 or 1.3.1) and which one the finished build was made from; **Play** shows it too. A version the launcher does not know appears as `?` with the start of its build ID. After changing versions, run **Set up** again.

### Reporting a problem

After a crash the launcher packs such a zip by itself. **Record a report** (on **Play** and **About**) starts the game with the Vulkan validation layer. Play until the problem shows, then close the game. The zip in `work/reports` (inside `~/.local/share/SMGRecomp/app` for the AppImage) holds the logs, your system, GPU and driver, and **a copy of your save file**, so the problem can be reproduced; your user name is removed from the texts. Look at it before you attach it to a public issue. To load a save from such a zip, unpack it and use **Import saves** on **Play**.

## Requirements

A 64-bit Linux desktop with a Vulkan driver (glibc 2.36 or newer: Debian 12, Ubuntu 24.04, Fedora 38), and your own copy of the game. Nothing else has to be installed for the AppImage. About 8 GB of free disk space for the unpacked game and the build.

## Download

Releases will be published at [github.com/Bikilo2/smg-ns-recomp](https://github.com/Bikilo2/smg-ns-recomp/releases). Download `SMG-launcher-<version>-linux-x86_64.AppImage`, `chmod +x` it and run it. It is self-contained: compiler, Python, recompiler and runtime are inside. On **Setup**, choose your dump folder or `.nup`, then **Set up**: this recompiles the game on your PC (game code cannot be shipped), which takes a few minutes. It works in `~/.local/share/SMGRecomp/app`, and its updater replaces the AppImage with the newest release. After an update the launcher asks you to run **Set up** again only if that version changes the game build; saves and settings are kept.

On start the AppImage adds itself to your application menu as **Super Mario Galaxy (recomp)**, with a **Play directly** action (`~/.local/share/applications/smg-ns-recomp.desktop`). `SMG_NO_DESKTOP_ENTRY=1` turns this off.

## Launcher from source

Building from the sources needs a compiler and development packages:

    # Fedora
    sudo dnf install clang cmake ninja-build make git pkgconf-pkg-config python3.12 alsa-lib-devel pipewire-devel pulseaudio-libs-devel libX11-devel libXext-devel libXcursor-devel libXi-devel libXrandr-devel libXfixes-devel libXScrnSaver-devel libXtst-devel libxkbcommon-devel wayland-devel wayland-protocols-devel libdecor-devel libdrm-devel mesa-libgbm-devel mesa-libEGL-devel dbus-devel systemd-devel libdav1d-devel libvorbis-devel libogg-devel libvpx-devel
    # Debian, Ubuntu
    sudo apt install clang cmake ninja-build make git pkg-config python3 python3-venv libasound2-dev libpipewire-0.3-dev libpulse-dev libx11-dev libxext-dev libxcursor-dev libxi-dev libxrandr-dev libxfixes-dev libxss-dev libxtst-dev libxkbcommon-dev libwayland-dev wayland-protocols libdecor-0-dev libdrm-dev libgbm-dev libegl-dev libdbus-1-dev libudev-dev libdav1d-dev libvorbis-dev libogg-dev libvpx-dev

For the launcher from source also Node.js, Rust, `webkit2gtk4.1-devel openssl-devel` (apt: `libwebkit2gtk-4.1-dev libssl-dev`).

    cd launcher && npm ci && npm run tauri build -- --no-bundle
    ./src-tauri/target/release/smg-launcher

1. On **Setup**, choose a folder holding `exefs/` and `romfs/` (**Browse**) or your **.nup**, then **Use these game files**. A dump in `smg/game/` is found by itself.
2. **Set up.** This fetches the recompiler, lifts your dump and compiles it.
3. **Play.**

The launcher is in English and German.

## Without the launcher

See [smg/README.md](smg/README.md), which also describes how it works and the known issues.

## Layout

| Path | What |
|---|---|
| [`smg/`](smg/) | Everything specific to the game: host code, lifter config, hook table, tools |
| [`launcher/`](launcher/README.md) | The launcher (Tauri) |
| [`third_party/fefw-recomp/`](third_party/fefw-recomp/MODIFICATIONS.md) | The runtime; changes are logged in `MODIFICATIONS.md` |
| [`tools/ci/`](tools/ci/) | Repository checks |

## Credits and legal

* This repository started from [Bikilo2/xc2-ns2-recomp-linux](https://github.com/Bikilo2/xc2-ns2-recomp-linux) at v0.5.2 (commit `e668ff6`), a fork of [weile10000/xc2-ns2-recomp](https://github.com/weile10000/xc2-ns2-recomp), which recompiles another game. The game-specific code was removed here; the runtime and the recompiler come from it.
* [nxrecomp](https://github.com/drakolordx7/nxrecomp): static ARM64 to C++ recompiler.
* Linux port of the runtime: [Bikilo2/xc2-ns2-recomp-linux](https://github.com/Bikilo2/xc2-ns2-recomp-linux).
* **Ryujinx** (MIT): shader translator and tiling tables used by the runtime's tools.
* [@capibawa](https://github.com/capibawa) ([nxnative](https://github.com/capibawa/nxnative)), [AksharDP/xc2-recomp](https://github.com/AksharDP/xc2-recomp) and [Lichii](https://github.com/zortos293/Lichii): findings the runtime builds on.
* `Goldoire/fefw-recomp` (repository since removed): base of the Switch runtime.
* Components and licences: [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

Licence: **GPL-3.0-or-later** ([LICENSE](LICENSE)). No licence here grants any right to Nintendo's code or assets.

Independent, non-commercial fan project, not affiliated with or endorsed by Nintendo. *Super Mario Galaxy* and *Nintendo Switch* are trademarks of Nintendo.
