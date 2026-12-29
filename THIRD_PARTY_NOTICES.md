# Third-party notices

This repository contains and links against third-party software. Components that are checked in are listed with
their path; components fetched at build time by CMake (`FetchContent`, see
`third_party/fefw-recomp/runtime/cmake/gfx_deps.cmake`) are listed with their upstream projects.

## Checked into this repository

| component | path | licence |
|---|---|---|
| fefw-recomp runtime (fork of Goldoire/fefw-recomp) | `third_party/fefw-recomp` | **GPL-3.0** (see its `LICENSE` and `MODIFICATIONS.md`) |
| AMD FidelityFX API headers | `third_party/fefw-recomp/runtime/third_party/amd_ffx_api` | MIT (see its `LICENSE.txt`) |
| AMD FidelityFX API, frame generation | `third_party/fefw-recomp/runtime/third_party/amd_ffx_api_fg` | MIT (see its `LICENSE.txt`) |
| AMD FidelityFX FSR 1 | `third_party/fefw-recomp/runtime/third_party/ffx_fsr1` | MIT (see its `LICENSE.txt`) |
| AMD FidelityFX FSR 3.1.4 upscaler and Vulkan backend (compiled into the Linux build; three lines changed, see its `README.txt`) | `third_party/fefw-recomp/runtime/third_party/ffx_fsr3` | MIT (see its `LICENSE.txt`) |
| NVIDIA Image Scaling | `third_party/fefw-recomp/runtime/third_party/nvidia_nis` | MIT (see its `LICENSE.txt`) |
| NVIDIA Streamline | `third_party/fefw-recomp/runtime/third_party/nvidia_streamline` | MIT (see its `license.txt`) |
| dav1d (movie decoding) | `third_party/fefw-recomp/runtime/third_party/dav1d` | BSD-2-Clause (see its `COPYING`) |
| DejaVu Sans (fonts) | `third_party/fefw-recomp/runtime/assets/fonts` | Bitstream Vera / public domain additions |
| Source Han Sans SC Regular (the HUD and overlay text face, shipped as `fonts\SourceHanSansSC-Regular.otf`) | `third_party/fefw-recomp/runtime/assets/fonts` | SIL OFL-1.1 (see `licenses/OFL-1.1.txt`); unmodified |
| Kenney input prompts | `third_party/fefw-recomp/runtime/assets/prompts` | CC0 |
| nxnative (findings the runtime comments refer to) | `third_party/fefw-recomp/runtime` | **MIT** (see `LICENSE.nxnative.MIT`) |
| miniz (inflate for 3D navigation mesh) | `third_party/miniz` | MIT (see its `LICENSE`) |
| zlib 1.3.1, part (PNG textures; the game's own copy of its loop runs natively) | `third_party/zlib` | zlib (see its `LICENSE`) |
| Skyrim Community Shaders (only the six-line multi-bounce AO approximation from its `package/Shaders/Common/Shading.hlsli` is derived; that formula is Jimenez et al. 2016) | `third_party/fefw-recomp/runtime/scripts/pbr_shaders/common/shading_math.glsl` | **GPL-3.0** (see the upstream `COPYING`: <https://github.com/doodlum/skyrim-community-shaders/blob/dev/COPYING>) |

## Tool sources

The tools under `third_party/fefw-recomp/tools/` keep their licence copies next to the material they cover:

| material | licence file | licence | what it is |
|---|---|---|---|
| Sascha Willems' Vulkan samples (commit `1cbc8d87`) | `tools/shaders/licenses/LICENSE.SaschaWillems-Vulkan.MIT` | MIT | the stand-in shader corpus in `tools/shaders/corpus/sascha_dksh/` is **compiled from** those samples' GLSL |
| Mesa NAK (`src/nouveau/compiler/nak/sm70_encode.rs`) | `tools/shaders/licenses/LICENSE.mesa-nak.MIT` | MIT | used by `tools/shaders/ampere/decoder`: the Volta+ encoders were **inverted into decode rules** (opcodes, field positions, modifier encodings); no source copied |
| Ryujinx / Ryubing | `tools/shaders/licenses/LICENSE.Ryubing.MIT`, `tools/tiling/licenses/LICENSE.Ryubing.MIT` | MIT | the shader translator packages and the tiling tables |
| SuperMarioWonderRecomp (BelmanteGu) | `tools/shaders/licenses/LICENSE.SuperMarioWonderRecomp.MIT`, `tools/tiling/licenses/LICENSE.SuperMarioWonderRecomp.MIT` | MIT | recompilation findings that both tools cross-check against |
| smo-recomp | `tools/shaders/licenses/LICENSE.smo-recomp.GPL-3.0` | GPL-3.0 | reference findings |
| astc-encoder | `tools/textures/licenses/LICENSE.astc-encoder.Apache-2.0` | Apache-2.0 | the ASTC encoder the texture tool drives (also fetched at build time) |
| bc7enc_rdo | `tools/textures/licenses/LICENSE.bc7enc_rdo` | see the file | BC7 encoder; it bundles **bc7e.ispc** (Apache-2.0, Binomial LLC) and **LodePNG** (Lode Vandevenne) |
| ISPC | `tools/textures/licenses/LICENSE.ispc.BSD-3-Clause` | BSD-3-Clause | the ISPC runtime the BC7 encoder is built with |

## Kept outside this repository

| component | where | licence |
|---|---|---|
| Ryujinx shader translator (`Spv.Generator`, `Ryujinx.Graphics.Shader`) | staged by `third_party/fefw-recomp/tools/shaders/scripts/setup_ryujinx.ps1`, not checked in | **MIT** |
| AMD FidelityFX FSR prebuilt DLLs (`v2.4.0` + `v1.1.4`) | Not in repository or release package | `v2.4.0` signedbin: AMD binary EULA; `v1.1.4`: MIT (see `runtime/THIRD_PARTY_NOTICES.md`) |

## Read for reference only, no code copied

| project | what |
|---|---|
| [AksharDP/xc2-recomp](https://github.com/AksharDP/xc2-recomp) | the Switch 1 recompilation, read to cross-check findings | **MIT** |

## Fetched at build time

| component | fetched by | licence |
|---|---|---|
| SDL3 | `runtime/cmake/gfx_deps.cmake` | Zlib |
| Vulkan-Headers | idem | Apache-2.0 |
| volk | idem | MIT |
| VulkanMemoryAllocator | idem | MIT |
| Dear ImGui | idem | MIT |
| zstd | idem | BSD-3-Clause |
| astc-encoder / bc7enc_rdo | texture transcoder step | Apache-2.0 / MIT |
| Ryujinx packages | `third_party/fefw-recomp/tools/shaders/scripts/setup_ryujinx.ps1` | MIT |
| FFmpeg 9.0.3 (Linux; only the AV1, VP9 and VP8 hardware decoders, built from the unmodified release and linked statically into `libsmg_rt.so`) | `runtime/cmake/media_deps.cmake`, from <https://ffmpeg.org/releases/> | LGPL-2.1-or-later (`licenses/LGPL-2.1.txt`) |
| nv-codec-headers n13.0.19.1 (Linux; declarations of the NVIDIA driver's decoder, used by FFmpeg) | idem | MIT |

## External tools the build expects on the machine

The Visual Studio Build Tools / MSVC runtime, LLVM (clang-cl, llvm-lib), CMake, Ninja, the .NET SDK, the Vulkan
SDK (spirv-as / spirv-dis / spirv-val / glslc) and NASM are used but not redistributed here; each carries
its own licence. [nxrecomp](https://github.com/drakolordx7/nxrecomp) (GPL-3.0) is not part of the repository: it is
fetched into `third_party/nxrecomp`. Python, zig and nxrecomp are redistributed only inside the Linux AppImage (below).

## Game code and assets

Not included, not licensed here. The lifted C++ that the build produces from the game's NSO modules is derived
from copyrighted code and is **not** covered by this repository's licence; do not redistribute builds.

## Linux AppImage

The AppImage (`tools/release/build-appimage.sh`) also carries, each with its licence text inside: [zig](https://ziglang.org) 0.17.1 (MIT; bundles LLVM/clang, Apache-2.0 with LLVM exceptions, and libc++), [Python](https://github.com/astral-sh/python-build-standalone) 3.12 (PSF) with lz4, capstone, pyelftools and zstandard, nxrecomp (GPL-3.0), and the system libraries libvpx, libvorbis, libogg and dav1d (BSD), WebKitGTK and GTK (LGPL). The sources are this repository at the release's tag.
