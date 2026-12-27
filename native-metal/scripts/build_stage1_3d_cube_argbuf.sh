#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
if (( $# )) && [[ $# != 1 || $1 != --offline ]]; then exit 2; fi
NM_VALIDATE=1
source "$(dirname "$0")/stage1_common.sh"
dir=$(mktemp -d "$out/volume.XXXXXX")
trap 'rm -rf "$dir"' EXIT
for src in air_render air_to_intel; do
    clang "${flags[@]}" "${includes[@]}" -c "native-metal/compiler/$src.c" -o "$dir/$src.o"
    objs+=("$dir/$src.o")
done
for name in volume argbuf glass_sdf; do
    src=volume
    if [[ $name == glass_sdf ]]; then src=msaa4x; fi
    if [[ $name != argbuf ]]; then
        xcrun -sdk macosx metal -Wall -Wextra -Werror -c "native-metal/tests/$src.metal" -o "$dir/$src.air"
        xcrun -sdk macosx metallib "$dir/$src.air" -o "$dir/$src.metallib"
    fi
    live=$name
    args=()
    if [[ $name == glass_sdf ]]; then live=liquid_glass; args+=(--sdf); fi
    clang "${flags[@]}" "${includes[@]}" "native-metal/xe_submit/${live}_live.c" \
        "${objs[@]}" "${libs[@]}" -framework IOKit -framework IOSurface -framework CoreFoundation -o "$dir/$name"
    if [[ ${1:-} == --offline ]]; then
        audit_stage1 "$dir/$name" "$name-"
        "$dir/$name" ${args[@]+"${args[@]}"} --offline "$dir/$src.metallib"
    else
        run_stage1 "$dir/$name" "$dir/$src.metallib" "$name-" ${args[@]+"${args[@]}"}
    fi
done
