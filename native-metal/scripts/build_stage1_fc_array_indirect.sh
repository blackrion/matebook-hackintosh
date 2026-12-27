#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
if (( $# )) && [[ $# != 1 || $1 != --offline ]]; then
    echo "Usage: $0 [--offline]" >&2
    exit 2
fi
NM_VALIDATE=1
source "$(dirname "$0")/stage1_common.sh"
dir=$(mktemp -d "$out/fc-array.XXXXXX")
trap 'rm -rf "$dir"' EXIT
for src in air_render air_to_intel isa_cache; do
    clang "${flags[@]}" "${includes[@]}" -c "native-metal/compiler/$src.c" -o "$dir/$src.o"
    objs+=("$dir/$src.o")
done
clang "${flags[@]}" "${includes[@]}" native-metal/tests/test_fc_corpus.c \
    "${objs[@]}" "${libs[@]}" -o "$dir/fc_corpus"
audit_stage1 "$dir/fc_corpus" fc-corpus-
"$dir/fc_corpus" /System/Library/PrivateFrameworks/SkyLight.framework/Resources/SkyLightShaders.air64.metallib \
    /System/Library/Frameworks/{CoreImage,QuartzCore}.framework/Resources/default.metallib \
    /System/Library/Frameworks/MetalPerformanceShaders.framework/Frameworks/*.framework/Resources/default.metallib
for name in func_const tex_array; do
    xcrun -sdk macosx metal -Wall -Wextra -Werror -c "native-metal/tests/$name.metal" -o "$dir/$name.air"
    xcrun -sdk macosx metallib "$dir/$name.air" -o "$dir/$name.metallib"
    args=()
    sources=("native-metal/xe_submit/${name}_live.c")
    if [[ $name == func_const ]]; then
        args+=("$dir")
    else
        sources+=(native-metal/xe_submit/indirect_live.c)
    fi
    clang "${flags[@]}" "${includes[@]}" \
        "${sources[@]}" "${objs[@]}" "${libs[@]}" \
        -framework IOKit -framework IOSurface -framework CoreFoundation -o "$dir/$name"
    if [[ ${1:-} == --offline ]]; then
        audit_stage1 "$dir/$name" "$name-"
        "$dir/$name" --offline ${args[@]+"${args[@]}"} "$dir/$name.metallib"
    else
        run_stage1 "$dir/$name" "$dir/$name.metallib" "$name-" ${args[@]+"${args[@]}"}
    fi
done
