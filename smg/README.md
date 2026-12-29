# smg - Super Mario Galaxy (010099C022B96000, v1.0.0, v1.2.0 and v1.3.1)

The game on the runtime in `third_party/fefw-recomp`. **Status (2026-12-25): boots, the films play as expected, and several
levels have been played; the game has not been played through.** The first gamepad is player 1 (`src/pad.cpp`); the star
pointer follows the gamepad's right stick or the mouse (`src/pointer.cpp`). F11 switches full screen, F3 the frame rate readout (`src/hud.cpp`).
The game renders for 1080p; a larger window only scales the picture.

## How it is put together

`main` is Nintendo's Hagi Wii layer. `hagi.config` has the JIT off, no module imports `nn::jit` and no PowerPC code was
found (archives in romfs were not opened), so static lifting is enough so far. `main` calls Vulkan directly:

| file | what |
|---|---|
| `recomp/config.py`, `sites/` | lifter config; one inline hook per version, for the star pointer (re-run `tools/lift.py` after a change) |
| `src/smg_boot.cpp` | loads the modules and enters at rtld with the main thread handle in x1 |
| `src/vk_bridge.cpp` | forwards Vulkan to the host driver; own window; surface, swapchain and submit adaptations; holds back commands recorded inside render passes |
| `src/movie.cpp` | answers `movie::Decoder` on the host (the films are VP9): the GPU through the runtime's FFmpeg (Vulkan Video, NVDEC), libvpx as fallback |
| `src/pad.cpp` | SDL gamepad as player 1 |
| `src/png.cpp` | libpng's row filters and zlib's loops and checksums run natively, and textures are decoded ahead on other cores, for a quicker start |
| `src/resolution.cpp` | other output sizes, up to 32:9, with `SMG_RESOLUTION=auto` or a name from `src/sizes.h` |
| `src/pointer.cpp` | the star pointer: right stick (click to switch), or the mouse (left button A, right button ZR) |
| `src/picker.cpp` | the list of amiibo dumps, drawn over the game |
| `tools/inspect_exefs.py`, `tools/lift.py` | check a dump, lift it |
| `tools/nup_extract.py`, `tools/fetch_nxrecomp.py` | unpack a `.nup`, fetch the recompiler |

`subsdk1` (glslc), `subsdk3` (OpenGL) and `subsdk4` (Vulkan driver) are not used; `subsdk3` does not lift.
The changes to the runtime are listed in [MODIFICATIONS.md](../third_party/fefw-recomp/MODIFICATIONS.md).

## Build and run

The [launcher](../launcher/README.md) does the steps below. This decrypts nothing. Unpack your own copy (`.nup`, package 0 = v1.0.0, an update package = the whole of v1.2.0 or v1.3.1) into
`smg/game/exefs` and `smg/game/romfs` with `smg/tools/nup_extract.py` (it does not sanitise file names; the launcher's unpacker does), then:

    python3.12 -m venv work/venv && work/venv/bin/pip install lz4 capstone pyelftools zstandard   # system packages: see "Launcher from source" in ../README.md
    python3 smg/tools/fetch_nxrecomp.py
    work/venv/bin/python smg/tools/lift.py
    cmake -S smg -B smg/build/cmake -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++
    cmake --build smg/build/cmake --target smg_boot
    mkdir -p smg/build/run && cd smg/build/run && ../cmake/smg_boot --exefs ../../game/exefs --romfs ../../game/romfs

`SMG_VK_TRACE=1` logs every Vulkan call. `VK_LOADER_LAYERS_ENABLE='*validation'` turns on the validation layer.

## Cutscenes

The game's `movie::Decoder` (in `subsdk0`) ends in the console's hardware decoder, which gave a black picture here.
`movie.cpp` replaces the constructor, so the object carries a method table of host functions; the runtime's symbol
overrides do not reach virtual calls, because the game's own linker fills the real table. The films have no audio track,
and the game's extractor still reads them.

## Commands recorded inside render passes

The game records texture uploads (`vkCmdCopyImage`, mip chains up to 1024x1024) and pipeline barriers inside render
passes. Vulkan forbids this. On an RTX 4080 (driver 620.85.02) it lost the device in most startups, with Xid 13
`CT Violation` in the kernel log. `vk_bridge.cpp` now records both right after the pass ends, so such a texture is one
pass late.

Dropping one kind of command at a time, 8 runs each, showed the copies to be the cause: without them 0 of 8 lost the
device, without only the barriers 7 of 8, without only the query pool resets 5 of 8. The barriers are held back to keep
their order with the copies. Only `vkCmdCopyImage` is treated as a copy; if a later scene loses the device, look for
other transfer commands inside a pass first.

Measured with 30 s runs: 5 of 8 lost the device before the change, 0 of 10 after it, and 4 of 4 with
`SMG_VK_NO_DEFER=1` (the old behaviour). One 180 s run presented 10,200 frames without a fault.

## Known issues

The validation layer still reports, without a known visible effect:

* query pool resets inside render passes;
* swapchain images used where the render pass expects a sampled image, and presented in the wrong layout;
* shader modules failing spirv-val (matrix layout and `ArrayStride` decorations);
* barriers whose access mask does not fit their stage mask, and image layouts that differ from what a pass or descriptor
  expects;
* mapped memory ranges with an unaligned size, and one semaphore signalled while already signalled;
* dual-source blending with the second output at location 1, beyond `maxFragmentDualSrcAttachments`.

The watchdog's `FREEZE: no frame tick` report is expected: the bridge does not feed the runtime's frame counter.
