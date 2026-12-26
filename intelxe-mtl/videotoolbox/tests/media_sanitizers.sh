#!/bin/bash
# SPDX-License-Identifier: MIT
# Recorded streams and host-only checks. No FFmpeg installation or GPU needed.
set -euo pipefail
cd "$(dirname "$0")"
: "${MESA_INCLUDE:?set MESA_INCLUDE to the directory containing vk_video}"
out=$(mktemp -d "${TMPDIR:-/tmp}/vt-sanitize.XXXXXXXX")
trap 'rm -rf "$out"' EXIT
export TMPDIR="$out" CLANG_MODULE_CACHE_PATH="$out/modules"
cc=("${CC:-clang}" -O1 -g -Wall -Wextra -fno-omit-frame-pointer -fsanitize=address,undefined
    -fno-sanitize-recover=all -I"$MESA_INCLUDE")
for codec in h264 hevc av1 vp9; do
    case "$codec" in h264) suffix=264 ;; hevc) suffix=265 ;; *) suffix=ivf ;; esac
    "${cc[@]}" "${codec}parse_test.c" "../vtdirect_$codec.c" -o "$out/$codec"
    for f in "$codec"/*."$suffix"; do
        "$out/$codec" "$f" "${f%.*}.txt"
        if [[ $suffix == ivf ]]; then "$out/$codec" --fuzz 1 200 "$f"; fi
    done
done
"${cc[@]}" nal_length_test.c ../vtdirect_{h264,hevc}.c -o "$out/nal"
"$out/nal"
"${cc[@]}" -I.. av1c_parse_test.c -o "$out/av1c"
"$out/av1c"
"${cc[@]}" color_meta_test.c ../vtdirect_{h264,hevc,av1}.c -framework CoreFoundation -framework CoreMedia \
    -framework CoreVideo -framework VideoToolbox -o "$out/color"
"$out/color"
