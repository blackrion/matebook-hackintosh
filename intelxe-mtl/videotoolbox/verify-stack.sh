#!/bin/bash
# SPDX-License-Identifier: MIT
# Check the exact files being staged, independently of any system installation.
set -euo pipefail
libs=${1:?usage: verify-stack.sh LIB_DIR [BIN_DIR]}
bins=${2:-$libs}
base=/Library/GPUBundles/nvmtl
check_macho() {
    local kind
    [[ -f $1 && ! -L $1 ]] || { echo "Missing file or unresolved symlink: $1" >&2; exit 1; }
    kind=$(file -b "$1")
    echo "$1: $kind"
    [[ $kind == "Mach-O 64-bit "*x86_64* ]]
    codesign --verify --strict "$1"
}
for name in libavutil.61.dylib libavcodec.63.dylib libintelxeav1dec.dylib libintelxevenc.dylib; do
    lib="$libs/$name"
    check_macho "$lib"
    [[ $(otool -D "$lib" | tail -1) == "$base/$name" ]]
    deps=$(otool -L "$lib" | awk 'NR>2 {print $1}')
    for dep in $deps; do
        case "$dep" in
            /usr/lib/*|/System/Library/*|"$base/libavutil.61.dylib"|"$base/libavcodec.63.dylib") ;;
            *) echo "Unexpected dependency in $name: $dep" >&2; exit 1 ;;
        esac
    done
    if [[ $name != libavutil.61.dylib ]]; then grep -Fxq "$base/libavutil.61.dylib" <<< "$deps"; fi
    if [[ $name == libintelxe* ]]; then grep -Fxq "$base/libavcodec.63.dylib" <<< "$deps"; fi
done
for name in vtdec vtenctest vtencq; do check_macho "$bins/$name"; done
