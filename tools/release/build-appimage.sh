#!/usr/bin/env bash
# Builds the launcher's AppImage. It is self-contained: besides the launcher it carries the zig compiler, a Python with
# the recompiler's packages, the recompiler, and the prebuilt runtime libsmg_rt.so with the few libraries it needs.
# Nothing has to be installed on the player's PC. What cannot be shipped is the game: Set up recompiles it from the
# player's own dump. Adapted from the Linux release script of xc2-ns2-recomp.
#
#   tools/release/build-appimage.sh [--version X.Y.Z] [--update-repo owner/name] [--out folder] [--worktree]
#                                   [--container [image]]
#       --container   compile the runtime and the launcher inside a podman container (default debian:12), so the AppImage
#                     runs on older distributions than the one you build on (glibc is the floor). Releases use this.
#       --worktree    take the files as they are now instead of HEAD (a test build, not a release)
#   tools/release/build-appimage.sh --smoke <file.AppImage> [image...]
#       test a built AppImage in rootless podman containers (default debian:12, ubuntu:24.04, fedora:44, archlinux:latest):
#       no compiler, no Python, no network once the test packages are in. Compiles a stand-in for the game with the bundled
#       compiler and starts it. With SMG_SMOKE_EXEFS=<your dump's exefs folder> it runs the whole setup on the real game.
set -euo pipefail

repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
work="$repo/work/release"
out="$repo/work/dist"
version=""; update_repo=""; worktree=""; container=""; image="debian:12"; smoke=""; smoke_images=()
while [ $# -gt 0 ]; do
    case "$1" in
        --version) version="$2"; shift 2 ;;
        --update-repo) update_repo="$2"; shift 2 ;;
        --out) out="$(realpath -m "$2")"; shift 2 ;;
        --worktree) worktree=1; shift ;;
        --container) container=1; if [ $# -gt 1 ] && [[ "$2" != --* ]]; then image="$2"; shift; fi; shift ;;
        --smoke)
            [ $# -gt 1 ] || { echo "--smoke needs an AppImage" >&2; exit 2; }
            smoke="$(realpath -m "$2")"; shift 2
            while [ $# -gt 0 ] && [[ "$1" != --* ]]; do smoke_images+=("$1"); shift; done ;;
        -h|--help) sed -n '2,/^set -euo/p' "$0" | sed '/^set -euo/d; s/^# \{0,1\}//'; exit 0 ;;
        *) echo "unknown option: $1" >&2; exit 2 ;;
    esac
done

# ---- pinned downloads ---------------------------------------------------------------------------------------------------------
ZIG_URL="https://ziglang.org/download/0.17.1/zig-x86_64-linux-0.17.1.tar.xz"
ZIG_SHA="3581863e3cbcfd0fce0efc682ce7e9e93da96668a977791d356a26d2a7e9b17a"
PY_URL="https://github.com/astral-sh/python-build-standalone/releases/download/20261215/cpython-3.12.16%2B20261215-x86_64-unknown-linux-gnu-install_only.tar.gz"
PY_SHA="bcf13b51a5db1de95ae4e72498c0d46f14dd79a7fee55b58cb7f4166687b9093"
PY_LIC_URL="https://github.com/astral-sh/python-build-standalone/releases/download/20261215/cpython-3.12.16%2B20261215-x86_64-unknown-linux-gnu-pgo%2Blto-full.tar.zst"
PY_LIC_SHA="eff872bb6a82e410bc3299ebde0ab017db93baace8635215644c27ed1a9c5cdf"
# what lift.py imports; capstone must stay at 5.0.9
LIFTER_PIP="lz4==4.4.5 capstone==5.0.9 pyelftools==0.33 zstandard==0.26.0"
# the headers FFmpeg is built with; their MIT notice is at the top of each header
NVCODEC_URL="https://github.com/FFmpeg/nv-codec-headers/archive/refs/tags/n13.0.19.1.tar.gz"
NVCODEC_SHA="c293161bd92dac53f2f8fab08abcd4f96773c3644a57b23c2260b4be2311ab2f"
NODE_URL="https://nodejs.org/dist/v22.24.0/node-v22.24.0-linux-x64.tar.xz"
NODE_SHA="d97f6cf3dcda8aac8401ffc168b0e6b6debb387a10816752e40e4bc88de33fa2"
RUSTUP_URL="https://static.rust-lang.org/rustup/archive/1.29.4/x86_64-unknown-linux-gnu/rustup-init"
RUSTUP_SHA="dd881cd289f588cae10e098b675fe77e2dc66cba7246a2ef2381f33a0f363c13"
RUST_VERSION="1.99.1"

fetch() {   # fetch <url> <sha256> <file>
    if [ -f "$3" ] && echo "$2  $3" | sha256sum -c - >/dev/null 2>&1; then return; fi
    mkdir -p "$(dirname "$3")"
    echo "downloading $1"
    curl -fsSL -o "$3.part" "$1"
    echo "$2  $3.part" | sha256sum -c - >/dev/null || { echo "sha256 mismatch for $1" >&2; rm -f "$3.part"; exit 1; }
    mv "$3.part" "$3"
}

# ---- the sources and the tools, staged on the build machine -------------------------------------------------------------------
stage="$work/stage"; cache="$work/cache"
payload="$stage/repo"; tools="$stage/toolchain"
paths=(smg third_party/fefw-recomp/runtime third_party/fefw-recomp/recomp third_party/fefw-recomp/tools/tiling
       third_party/fefw-recomp/tools/textures/include third_party/fefw-recomp/tools/textures/licenses
       third_party/fefw-recomp/LICENSE third_party/fefw-recomp/MODIFICATIONS.md third_party/miniz third_party/zlib tools/ci
       licenses LICENSE LICENSE.nxnative.MIT THIRD_PARTY_NOTICES.md README.md README.de.md)

stage_sources() {
    rm -rf "$stage"
    mkdir -p "$payload" "$tools" "$out" "$cache"
    cd "$repo"
    if [ -n "$worktree" ]; then
        git ls-files -z --cached --others --exclude-standard -- "${paths[@]}" launcher |
            while IFS= read -r -d '' f; do [ ! -f "$f" ] || printf '%s\0' "$f"; done |
            tar --null -T - -cf - | tar -xf - -C "$payload"
    else
        git archive HEAD "${paths[@]}" launcher | tar -x -C "$payload"
    fi
    mkdir -p "$stage/src" && mv "$payload/launcher" "$stage/src/launcher"
    # the recompiler, from the pinned archive, so Set up does not have to download it
    python3 "$payload/smg/tools/fetch_nxrecomp.py"
    mv "$payload"/work/*.tar.gz "$cache/" && rmdir "$payload/work"
    # a test build gets a new one every time, so the launcher unpacks it again
    if [ -n "$worktree" ]; then echo "$stamp worktree"; else echo "$version $sha"; fi > "$payload/PAYLOAD-VERSION"
    # what the player's build of the game is made from (this script sets the flags): while it stays the same, a new
    # version needs no new Set up
    { (cd "$payload" && find smg third_party -type f ! -name '*.pyc' -print0 | LC_ALL=C sort -z | xargs -0 sha256sum)
      sha256sum < "$repo/tools/release/build-appimage.sh"; } | sha256sum | cut -d' ' -f1 > "$payload/BUILD-KEY"
}

stage_tools() {
    fetch "$ZIG_URL" "$ZIG_SHA" "$cache/zig.tar.xz"
    mkdir -p "$tools/zig" "$tools/python"
    tar -xJf "$cache/zig.tar.xz" -C "$tools/zig" --strip-components=1
    fetch "$PY_URL" "$PY_SHA" "$cache/python.tar.gz"
    tar -xzf "$cache/python.tar.gz" -C "$tools/python" --strip-components=1
    # shellcheck disable=SC2086   # one argument per package
    "$tools/python/bin/python3" -I -m pip install --disable-pip-version-check --no-warn-script-location --only-binary :all: -q $LIFTER_PIP
    "$tools/python/bin/python3" -I -m pip freeze > "$tools/python/PACKAGES.txt"
    find "$tools/python" "$payload" -name __pycache__ -type d -prune -exec rm -rf {} +

    local lic="$payload/licenses" header
    mkdir -p "$lic/python" "$lic/nv-codec-headers"
    fetch "$PY_LIC_URL" "$PY_LIC_SHA" "$cache/python-full.tar.zst"
    tar --zstd -xf "$cache/python-full.tar.zst" -C "$lic/python" --strip-components=2 python/licenses
    fetch "$NVCODEC_URL" "$NVCODEC_SHA" "$cache/nv-codec-headers.tar.gz"
    rm -rf "$cache/nv-codec-headers" && mkdir -p "$cache/nv-codec-headers"
    tar -xzf "$cache/nv-codec-headers.tar.gz" -C "$cache/nv-codec-headers" --strip-components=1
    for header in "$cache"/nv-codec-headers/include/ffnvcodec/*.h; do
        echo "== include/ffnvcodec/$(basename "$header")"
        awk '/\/\*/ { on = 1 } on { print } on && /\*\// { exit }' "$header"
    done > "$lic/nv-codec-headers/LICENSE.txt"
}

# ---- what compiles (in the container, when there is one) ----------------------------------------------------------------------
package_licence() {   # package_licence <library> <file>: the licence text of the distribution package it comes from
    local real pkg
    real="$(readlink -f "$1")"
    if command -v dpkg >/dev/null; then
        pkg="$(dpkg -S "*/$(basename "$real")" | head -1 | cut -d: -f1)"
        cat "/usr/share/doc/$pkg/copyright" > "$2" || true
    elif command -v rpm >/dev/null; then
        pkg="$(rpm -qf --qf '%{NAME}\n' "$real" | head -1)"
        rpm -qL "$pkg" | xargs -r cat > "$2" || true
    fi
    [ -s "$2" ] || { echo "no licence text found for $1" >&2; return 1; }
}

# libsmg_rt.so (runtime + the game's host code) and the shared libraries it needs that a desktop does not already have
build_runtime() {
    local b="$work/rt-build" lib
    rm -f "$b/CMakeCache.txt"
    NXRT_CACHE="$cache" cmake -S "$payload/smg" -B "$b" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang \
        -DCMAKE_CXX_COMPILER=clang++ -DSMG_SPLIT_RT=ON "-DSMG_BUILD_STAMP=$stamp" "-DNXRT_DEPS_DIR=$cache/deps"
    cmake --build "$b" --target smg_rt
    mkdir -p "$tools/runtime" "$payload/licenses/runtime"
    cp "$b/libsmg_rt.so" "$tools/runtime/"
    printf '%s\n' "$stamp" > "$tools/runtime/SMG_BUILD_STAMP"
    ldd "$b/libsmg_rt.so" | awk '/=> \// {print $3}' | grep -Ev '/(libc|libm|libdl|libpthread|librt|libstdc\+\+|libgcc_s|ld-linux[^/]*)\.so' |
        while read -r lib; do
            cp -L "$lib" "$tools/runtime/$(basename "$lib")"
            package_licence "$lib" "$payload/licenses/runtime/$(basename "$lib").txt"
        done
    strip --strip-unneeded "$tools"/runtime/*.so* 2>/dev/null || true
    # each library finds its neighbours in the folder it sits in
    # shellcheck disable=SC2016   # $ORIGIN is for the dynamic loader
    for lib in "$tools"/runtime/*.so*; do patchelf --set-rpath '$ORIGIN' "$lib"; done
    # SDL3, Dear ImGui, volk, VMA, the Vulkan headers and zstd: their texts from the sources just built
    local n f
    for n in sdl3 imgui volk vma vulkan_headers zstd; do
        for f in "$b/_deps/$n-src"/LICENSE* "$b/_deps/$n-src"/COPYING*; do
            [ ! -f "$f" ] || cp "$f" "$payload/licenses/runtime/$n.$(basename "$f")"
        done
    done
}

# What must hold for any AppImage: no game data, and a licence file for each component it bundles. Takes the extracted tree
# (or the bundler's AppDir), prints one line per problem.
check_contents() {   # check_contents <root>
    local root="$1" r="$1/usr/share/smg-recomp/repo" t="$1/usr/share/smg-recomp/toolchain" bad=0 f d n
    problem() { echo "$1"; bad=1; }
    need() {   # need <component> <licence file pattern>...
        local what="$1"; shift
        for f in "$@"; do compgen -G "$f" >/dev/null && return 0; done
        problem "no licence file for $what"
    }
    for f in "$r/PAYLOAD-VERSION" "$r/third_party/nxrecomp/recomp/nxrecomp" "$t/zig/zig" "$t/python/bin/python3" "$t/runtime/libsmg_rt.so"; do
        [ -e "$f" ] || problem "missing: ${f#"$root"/}"
    done
    [ "$bad" = 0 ] || return 1
    while IFS= read -r f; do problem "game data: ${f#"$root"/}"; done < <(find "$root" \( -iname '*.nso' -o -iname '*.nup' -o -iname '*.nsp' \
        -o -iname '*.xci' -o -iname '*.nca' -o -iname 'prod.keys' -o -iname 'main.npdm' -o -iname '*.webm' -o -iname '*.thp' \))
    while IFS= read -r f; do
        [ "$(head -c 4 "$f" | tr -d '\0')" != NSO0 ] || problem "game data: ${f#"$root"/}"
    done < <(find "$root" -type f \( -name main -o -name sdk -o -name 'subsdk[0-4]' -o -name rtld \))

    need "this project" "$r/LICENSE"
    need "fefw-recomp" "$r/third_party/fefw-recomp/LICENSE"
    need "nxrecomp" "$r/third_party/nxrecomp/LICENSE"
    need "miniz" "$r/third_party/miniz/LICENSE*"
    need "zlib" "$r/third_party/zlib/LICENSE"
    need "zig" "$t/zig/LICENSE"
    need "Python" "$t/python/lib/python3.*/LICENSE.txt"
    need "the libraries built into Python (OpenSSL and others)" "$r/licenses/python/LICENSE.openssl*"
    for d in "$t"/python/lib/python3.*/site-packages/*.dist-info; do
        [ -d "$d" ] || continue
        n="$(basename "$d" .dist-info)"
        [ -n "$(find "$d" \( -iname '*licen[cs]e*' -o -iname 'copying*' \) -print -quit)" ] || need "the Python package $n" "$r/licenses/python/LICENSE.${n%-*}.txt"
    done
    for n in sdl3 imgui volk vma vulkan_headers zstd; do need "$n" "$r/licenses/runtime/$n.*"; done
    need "FidelityFX FSR 3.1" "$r/third_party/fefw-recomp/runtime/third_party/ffx_fsr3/LICENSE*"
    need "FFmpeg (LGPL-2.1)" "$r/licenses/LGPL-2.1.txt"
    need "nv-codec-headers" "$r/licenses/nv-codec-headers/LICENSE.txt"
    for f in "$t"/runtime/*.so*; do
        n="$(basename "$f")"
        [ "$n" = libsmg_rt.so ] || need "toolchain/runtime/$n" "$r/licenses/runtime/$n.txt"
    done
    need "WebKitGTK" "$root/usr/share/doc/libwebkit2gtk*/copyright"
    need "GTK" "$root/usr/share/doc/libgtk-3*/copyright"
    return "$bad"
}

# the bundler's libraries that came without their licence text (linuxdeploy copies most copyright files, not all)
unlicensed_libraries() {   # unlicensed_libraries <AppDir>
    local lib pkg found
    while IFS= read -r lib; do
        [ ! -s "$1/usr/share/smg-recomp/repo/licenses/libraries/$(basename "$lib").txt" ] || continue
        found=""
        for pkg in $(dpkg -S "*/$(basename "$lib")" 2>/dev/null | sed 's/:.*//' | sort -u); do
            [ ! -f "$1/usr/share/doc/$pkg/copyright" ] || found=1
        done
        [ -n "$found" ] || printf '%s\n' "$lib"
    done < <(find "$1/usr/lib" -type f -name '*.so*')
}

build_launcher() {
    export CARGO_TARGET_DIR="$work/target"
    export NO_STRIP=true                 # linuxdeploy's strip cannot read newer ELF sections
    export APPIMAGE_EXTRACT_AND_RUN=1    # its tools run without FUSE
    [ -z "$update_repo" ] || export SMG_UPDATE_REPO="$update_repo"
    cat > "$stage/bundle.json" <<JSON
{"version":"$version","bundle":{"active":true,"targets":["appimage"],"linux":{"appimage":{"files":{"/usr/share/smg-recomp/repo":"$payload","/usr/share/smg-recomp/toolchain":"$tools"}}}}}
JSON
    local bundle="$CARGO_TARGET_DIR/release/bundle/appimage" appdir lib built name
    cd "$stage/src/launcher"
    npm ci --ignore-scripts --no-audit --no-fund
    rm -rf "$bundle"
    npm run tauri build -- --bundles appimage --config "$stage/bundle.json"
    find_appdir() { find "$bundle" -maxdepth 1 -type d -name '*.AppDir' | head -1; }
    # which libraries the bundler takes is only known afterwards: add the texts it left out and bundle once more
    if command -v dpkg >/dev/null; then
        lib="$(unlicensed_libraries "$(find_appdir)")"
        if [ -n "$lib" ]; then
            mkdir -p "$payload/licenses/libraries"
            while IFS= read -r lib; do package_licence "$lib" "$payload/licenses/libraries/$(basename "$lib").txt"; done <<<"$lib"
            rm -rf "$bundle"
            npm run tauri build -- --bundles appimage --config "$stage/bundle.json"
        fi
    else
        echo "note: the licence of each library in usr/lib is only checked on Debian-family build machines" >&2
    fi
    built="$(find "$bundle" -maxdepth 1 -name '*.AppImage' | head -1)"
    [ -n "$built" ] || { echo "the bundler produced no AppImage" >&2; exit 1; }
    appdir="$(find_appdir)"
    if command -v dpkg >/dev/null; then
        check_contents "$appdir" || { echo "the AppImage is not releasable (see above)" >&2; exit 1; }
    else
        check_contents "$appdir" || echo "note: a test build only; release builds use --container" >&2
    fi
    name="SMG-launcher-$version-linux-x86_64.AppImage"
    cp "$built" "$out/$name"
    ( cd "$out" && sha256sum "$name" > "$name.sha256" )
    echo "built $out/$name"
    echo "glibc needed by the runtime: $(objdump -T "$tools/runtime/libsmg_rt.so" 2>/dev/null | grep -o 'GLIBC_[0-9.]*' | sort -Vu | tail -1)"
}

# ---- smoke test ---------------------------------------------------------------------------------------------------------------
# Inside a container that has no compiler and no Python. Ends with "RESULT ok" or "RESULT <reasons>".
smoke_inner() {
    local reasons=() root r t a pid="" i seen="" out stamp
    export HOME=/tmp/home DISPLAY=:99
    mkdir -p "$HOME" /tmp/smoke && cd /tmp/smoke
    cp /app.AppImage app && chmod +x app
    ./app --appimage-extract >/dev/null || { echo "RESULT the AppImage cannot be extracted"; return 1; }
    root=/tmp/smoke/squashfs-root; a="$root/usr/share/smg-recomp"; r="$a/repo"; t="$a/toolchain"
    for i in clang gcc g++ python3 cmake; do ! command -v "$i" >/dev/null || echo "note: this image has $i"; done

    Xvfb :99 -screen 0 1280x1024x24 -nolisten tcp >/tmp/xvfb.log 2>&1 &
    for i in $(seq 50); do xdotool getmouselocation >/dev/null 2>&1 && break; sleep 0.2; done
    ./app --appimage-extract-and-run >launcher.log 2>&1 &
    pid=$!
    for i in $(seq 120); do
        if xdotool search --name "Super Mario Galaxy" >/dev/null 2>&1; then seen=1; break; fi
        kill -0 "$pid" 2>/dev/null || break
        sleep 1
    done
    [ -z "$seen" ] || sleep 5
    if ! kill -0 "$pid" 2>/dev/null; then reasons+=("launcher exited: $(tail -n 3 launcher.log | tr '\n' ' ')")
    elif [ -z "$seen" ]; then reasons+=("no launcher window after 120 s"); fi
    echo "---- launcher output"; tail -n 20 launcher.log
    kill "$pid" 2>/dev/null || true

    "$t/zig/zig" version || reasons+=("zig does not run")
    "$t/python/bin/python3" -I -B -c 'import capstone, lz4.block, elftools, zstandard' || reasons+=("Python packages missing")
    stamp="$(cat "$t/runtime/SMG_BUILD_STAMP")"
    # a writable copy of the sources, as the launcher makes one
    cp -r "$r" /tmp/smoke/work-repo && chmod -R u+w /tmp/smoke/work-repo
    r=/tmp/smoke/work-repo
    if [ -d /exefs ]; then
        ( cd "$r" && export PYTHONDONTWRITEBYTECODE=1 &&
          "$t/python/bin/python3" smg/tools/lift.py /exefs > /tmp/smoke/setup.log 2>&1 &&
          "$t/python/bin/python3" smg/tools/build_bundled.py --toolchain "$t" >> /tmp/smoke/setup.log 2>&1 ) ||
            reasons+=("setup on the game failed: $(tail -n 3 /tmp/smoke/setup.log | tr '\n' ' ')")
        tail -n 4 /tmp/smoke/setup.log
    else
        # a stand-in for the lifted code: empty modules, compiled and linked like the game
        for i in rtld main subsdk0 subsdk2 sdk; do
            mkdir -p "$r/smg/build/lift/$i"
            printf '#include <nxrecomp/ctx.h>\nextern "C" { extern const NxModule nxmod_%s = {}; extern const uint32_t nxmod_%s_abi = 0; }\n' \
                "$i" "$i" > "$r/smg/build/lift/$i/c_0000.cpp"
        done
        printf '' > "$r/smg/build/lift/main/build.id"
        "$t/python/bin/python3" -B "$r/smg/tools/build_bundled.py" --toolchain "$t" > /tmp/smoke/setup.log 2>&1 ||
            reasons+=("the bundled compiler failed: $(tail -n 3 /tmp/smoke/setup.log | tr '\n' ' ')")
    fi
    if [ -x "$r/smg/build/cmake/smg_boot" ]; then
        # without arguments it says how to call it and ends with 2: everything loaded and the two halves match
        out="$("$r/smg/build/cmake/smg_boot" 2>&1)" && i=0 || i=$?
        [[ "$i" = 2 && "$out" == *usage:* ]] || reasons+=("the built game does not start (status $i, build $stamp): $(echo "$out" | head -n 1)")
        out="$(ldd -r "$r/smg/build/cmake/smg_boot" 2>&1 | grep -E 'not found|undefined symbol' || true)"
        [ -z "$out" ] || reasons+=("unresolved: $(echo "$out" | head -n 3 | tr '\n' ' ')")
    fi

    if [ ${#reasons[@]} -eq 0 ]; then echo "RESULT ok"; return 0; fi
    echo "RESULT $(printf '%s; ' "${reasons[@]}")"
    return 1
}

smoke_one() {   # smoke_one <image> <log file>
    local image="$1" log="$2" tag result mounts=()
    tag="localhost/smg-smoke-$(printf '%s' "$image" | tr -c 'a-z0-9' '-')"
    # Besides Xvfb and xdotool, the libraries an AppImage leaves to the desktop (fonts, GL, Wayland client, ALSA)
    if ! timeout -k 10 900 podman build -t "$tag" -f - "$work/smoke/context" >"$log" 2>&1 <<DOCKER
FROM $image
RUN if command -v apt-get >/dev/null; then export DEBIAN_FRONTEND=noninteractive; apt-get update && \\
        asound=libasound2; ! apt-cache show libasound2t64 >/dev/null 2>&1 || asound=libasound2t64; \\
        apt-get install -y --no-install-recommends xvfb xauth xdotool libfontconfig1 libfreetype6 libfribidi0 libharfbuzz0b \\
            libwayland-client0 libegl1 libgles2 libgl1 libgbm1 libdrm2 libgpg-error0 \$asound; \\
    elif command -v dnf >/dev/null; then dnf install -y xorg-x11-server-Xvfb xdotool findutils fontconfig freetype fribidi harfbuzz \\
            libwayland-client libglvnd-egl libglvnd-gles libglvnd-glx mesa-libgbm libdrm libgpg-error alsa-lib; \\
    else pacman -Syu --noconfirm xorg-server-xvfb xdotool fontconfig freetype2 fribidi harfbuzz wayland libglvnd mesa libdrm \\
            libgpg-error alsa-lib; fi
DOCKER
    then echo "the test packages could not be installed (see $log)"; return 1; fi
    mounts=(-v "$smoke:/app.AppImage:ro")
    [ -z "${SMG_SMOKE_EXEFS:-}" ] || mounts+=(-v "$(realpath "$SMG_SMOKE_EXEFS"):/exefs:ro")
    podman run --rm --network=none --security-opt label=disable --timeout "${SMG_SMOKE_TIMEOUT:-900}" "${mounts[@]}" "$tag" \
        bash -c "set -uo pipefail
$(declare -f smoke_inner)
smoke_inner" >>"$log" 2>&1 || true
    result="$(sed -n 's/^RESULT //p' "$log" | tail -n 1)"
    [ -n "$result" ] || result="the container ended without a result (see $log)"
    echo "$result"
    [ "$result" = ok ]
}

run_smoke() {
    local logs="$work/smoke" image slug failed=0
    command -v podman >/dev/null || { echo "podman is needed for --smoke" >&2; exit 1; }
    [ -f "$smoke" ] || { echo "no such file: $smoke" >&2; exit 1; }
    [ ${#smoke_images[@]} -gt 0 ] || smoke_images=(debian:12 ubuntu:24.04 fedora:44 archlinux:latest)
    mkdir -p "$logs/context"
    for image in "${smoke_images[@]}"; do
        slug="$(printf '%s' "$image" | tr -c 'a-z0-9.' '-')"
        printf '%s: ' "$image"
        smoke_one "$image" "$logs/$slug.log" || failed=1
    done
    echo "logs: $logs"
    return "$failed"
}

if [ -n "$smoke" ]; then
    run_smoke && exit 0
    exit 1
fi

[ -n "$version" ] || version="$(sed -n 's/.*"version": *"\([^"]*\)".*/\1/p' "$repo/launcher/src-tauri/tauri.conf.json" | head -1)"
[[ "$version" =~ ^[0-9]+\.[0-9]+\.[0-9]+([-+][0-9A-Za-z.-]+)?$ ]] || { echo "not a version: $version" >&2; exit 2; }
sha="$(git -C "$repo" rev-parse --short HEAD)"
stamp="$version-$sha-$(date +%s)"
if [ -n "$container" ]; then
    command -v podman >/dev/null || { echo "podman is needed for --container" >&2; exit 1; }
    fetch "$RUSTUP_URL" "$RUSTUP_SHA" "$cache/rustup-init"
    fetch "$NODE_URL" "$NODE_SHA" "$cache/node.tar.xz"
fi
stage_sources
stage_tools

if [ -z "$container" ]; then
    build_runtime
    build_launcher
    exit 0
fi
# The compile steps run in the container (its glibc is the AppImage's floor); it sees the release folder and the output
# folder, not the checkout.
podman run --rm -v "$work:$work:z" -v "$out:$out:z" "$image" bash -euo pipefail -c "
export DEBIAN_FRONTEND=noninteractive
apt-get update -qq
apt-get install -y -qq --no-install-recommends curl ca-certificates build-essential clang cmake ninja-build make git pkg-config \
    file xz-utils patchelf binutils python3 libasound2-dev libpipewire-0.3-dev libpulse-dev libx11-dev libxext-dev libxcursor-dev \
    libxi-dev libxrandr-dev libxfixes-dev libxss-dev libxtst-dev libxkbcommon-dev libwayland-dev wayland-protocols libdecor-0-dev \
    libdrm-dev libgbm-dev libegl-dev libdbus-1-dev libudev-dev libusb-1.0-0-dev libdav1d-dev libvorbis-dev libogg-dev libvpx-dev \
    libwebkit2gtk-4.1-dev libssl-dev libayatana-appindicator3-dev librsvg2-dev libxdo-dev >/dev/null
mkdir -p /opt/node && tar -xJf '$cache/node.tar.xz' -C /opt/node --strip-components=1 && export PATH=/opt/node/bin:\$PATH
cp '$cache/rustup-init' /tmp/rustup-init && chmod +x /tmp/rustup-init
/tmp/rustup-init -y --profile minimal --default-toolchain $RUST_VERSION >/dev/null
. \$HOME/.cargo/env
$(declare -f package_licence build_runtime check_contents unlicensed_libraries build_launcher)
work='$work'; cache='$cache'; stage='$stage'; payload='$payload'; tools='$tools'; out='$out'
version='$version'; stamp='$stamp'; update_repo='$update_repo'
build_runtime
build_launcher"
