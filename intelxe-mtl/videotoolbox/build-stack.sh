#!/bin/bash
# SPDX-License-Identifier: MIT
# Build only in a dedicated directory outside Git. No installation or root access.
# Usage: [MESA_INCLUDE=... JOBS=8] build-stack.sh OUT [--without-dav1d]
set -euo pipefail
export LC_ALL=C
here=$(cd "$(dirname "$0")" && pwd -P)
die() { echo "build-stack: $*" >&2; exit 1; }
if [[ $# -gt 0 && $1 != --* ]]; then OUT=$1; shift; fi
: "${OUT:?usage: build-stack.sh OUT [--without-dav1d]}"
case "$*" in
    "") dav1d=yes ;;
    --without-dav1d) dav1d=no ;;
    *) die "usage: build-stack.sh OUT [--without-dav1d]" ;;
esac
MESA_INCLUDE=${MESA_INCLUDE:-$here/../external/Vulkan-Headers/include}
[[ -f "$MESA_INCLUDE/vulkan/vulkan.h" && -d "$MESA_INCLUDE/vk_video" ]] ||
    die "set MESA_INCLUDE to Vulkan-Headers/include"
MESA_INCLUDE=$(cd "$MESA_INCLUDE" && pwd -P)
parent=$OUT
while [[ ! -d "$parent" ]]; do parent=$(dirname "$parent"); done
if git -C "$parent" rev-parse --is-inside-work-tree >/dev/null 2>&1; then die "OUT must be outside Git"; fi
mkdir -p "$OUT"
OUT=$(cd "$OUT" && pwd -P)
cd "$OUT"
if git rev-parse --is-inside-work-tree >/dev/null 2>&1; then die "OUT must be outside Git"; fi
export OUT MESA_INCLUDE FFMPEG_INSTALL="$OUT/ffmpeg-install"
export SDK=${SDK:-$(xcrun --sdk macosx --show-sdk-path)}
export SDKROOT="$SDK" TMPDIR="$OUT/tmp" CLANG_MODULE_CACHE_PATH="$OUT/clang-modules"
# ld64 calculates LC_UUID before stripping the debug map with temporary object names.
export VT_DEBUG_FLAG=-g0
mkdir -p cache "$TMPDIR"
jobs=${JOBS:-8}
[[ $jobs =~ ^[1-9][0-9]*$ ]] || die "JOBS must be positive"

fetch() {
    local url=$1 hash=$2 archive=cache/${1##*/}
    if [[ ! -f "$archive" ]]; then
        curl --fail --silent --show-error --location --proto '=https' --retry 2 \
            --connect-timeout 20 --max-time 300 -o "$archive.part" "$url"
        echo "$hash  $archive.part" | shasum -a 256 -c -
        mv "$archive.part" "$archive"
    else
        echo "$hash  $archive" | shasum -a 256 -c -
    fi
}
fetch https://ffmpeg.org/releases/ffmpeg-9.0.2.tar.xz \
    8c3850283eb25fa026482078a04051e0be17347b09ef81a0849bec15a96e002e
if [[ $dav1d == yes ]]; then
    fetch https://download.videolan.org/pub/videolan/dav1d/1.5.2/dav1d-1.5.2.tar.xz \
        cce88ebcffd3f790bde49caa75f97b9cc2dd54ca8f57e38c62707266ec71bc4e
fi

# Cache the development prefix only. Always compile both VT libraries and the
# harnesses against this checkout, including on GitHub Actions cache hits.
key=$({
    echo "dav1d=$dav1d"
    xcrun clang --version
    xcrun --sdk "$SDK" --show-sdk-build-version
    (cd "$here" && shasum -a 256 build-stack.sh ffmpeg/*.sh ffmpeg/*.patch)
    (cd "$MESA_INCLUDE" && shasum -a 256 vulkan/*.h vk_video/*.h)
} | shasum -a 256 | awk '{print $1}')
if [[ -f ffmpeg-install/build-key && $(cat ffmpeg-install/build-key) == "$key" ]] &&
   (cd ffmpeg-install && shasum -a 256 -c --quiet SHA256SUMS); then
    echo "Reusing verified FFmpeg 9.0.2 prefix (dav1d=$dav1d)"
else
    for dir in ffmpeg-build ffmpeg-install; do
        if [[ -e "$dir" && ! -f "$dir/build-key" ]]; then die "unmanaged directory: $OUT/$dir"; fi
    done
    rm -rf ffmpeg-build
    mkdir ffmpeg-build
    echo "$key" > ffmpeg-build/build-key
    (
        cd ffmpeg-build
        tar -xf ../cache/ffmpeg-9.0.2.tar.xz
        "$here/ffmpeg/apply-patches.sh" ffmpeg-9.0.2
        if [[ $dav1d == yes ]]; then
            command -v meson >/dev/null && command -v ninja >/dev/null ||
                die "install Meson and Ninja for static dav1d or use --without-dav1d"
            tar -xf ../cache/dav1d-1.5.2.tar.xz
            CC="xcrun clang -arch x86_64 -mmacosx-version-min=15.0" meson setup dav1d-build dav1d-1.5.2 \
                --prefix="$PWD/deps" --libdir=lib --buildtype=release --default-library=static \
                -Db_staticpic=true -Denable_asm=false -Denable_tests=false -Denable_tools=false
            ninja -C dav1d-build -j "$jobs" install
        fi
        # Keep host paths out of avcodec_configuration().
        ln -s "$MESA_INCLUDE" vk-include
        cp "$here/ffmpeg/pkg-config-dav1d.sh" pkg-config
        FFMPEG_SRC=ffmpeg-9.0.2 MESA_INCLUDE=vk-include PREFIX=install PKG_CONFIG=./pkg-config \
            "$here/ffmpeg/configure-shared.sh" "$@"
        # ffbuild otherwise passes -L for every disabled library to ld64.
        make -j "$jobs" ALLFFLIBS="avcodec avutil"
        make install ALLFFLIBS="avcodec avutil"
        for lib in install/lib/libav*.*.*.*.dylib; do codesign -f -s - "$lib"; done
        cp build-key install/
        cd install
        find include lib -type f | sort | xargs shasum -a 256 > SHA256SUMS
    )
    rm -rf ffmpeg-install
    mv ffmpeg-build/install ffmpeg-install
fi

"$here/build.sh"
"$here/encoder/build.sh"
"$here/verify-stack.sh" "$OUT"
xcrun --sdk "$SDK" clang -arch x86_64 -mmacosx-version-min=15.0 -Wall -Werror \
    -I"$FFMPEG_INSTALL/include" "$here/tests/stack_smoke.c" -L"$FFMPEG_INSTALL/lib" \
    -lavcodec -lavutil -o "$TMPDIR/stack-smoke"
codesign -f -s - "$TMPDIR/stack-smoke"
DYLD_LIBRARY_PATH="$OUT" "$TMPDIR/stack-smoke" "$dav1d"
shasum -a 256 libavcodec.63.dylib libavutil.61.dylib libintelxeav1dec.dylib libintelxevenc.dylib \
    vtdec vtenctest vtencq > SHA256SUMS
