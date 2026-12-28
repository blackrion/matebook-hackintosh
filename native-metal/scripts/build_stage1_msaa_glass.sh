#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
if (( $# )) && [[ $# != 1 || $1 != --offline ]]; then
    echo "Usage: $0 [--offline]" >&2
    exit 2
fi
NM_VALIDATE=1
source "$(dirname "$0")/stage1_common.sh"
"${cc[@]}" "${flags[@]}" "${includes[@]}" -c native-metal/compiler/air_render.c -o "$out/wave15.o"
for name in msaa4x liquid_glass simdgroup; do
    lib="$out/msaa4x.metallib"
    if [[ $name != liquid_glass ]]; then
        xcrun -sdk macosx metal -Wall -Wextra -Werror -c "native-metal/tests/${name/simdgroup/simdgroup_ops}.metal" -o "$out/$name.air"
        lib="$out/$name.metallib"
        xcrun -sdk macosx metallib "$out/$name.air" -o "$lib"
    fi
    extra=(-framework IOSurface -framework CoreFoundation)
    if [[ $name == simdgroup ]]; then extra=(native-metal/compiler/air_to_intel.c); fi
    exe="$out/${name}_live"
    stage_build "${flags[@]}" "${includes[@]}" "native-metal/xe_submit/${name}_live.c" "${extra[@]}" \
        "$out/wave15.o" "${objs[@]}" "${libs[@]}" -framework IOKit -o "$exe"
    widths=(0)
    if [[ $name == simdgroup ]]; then widths=(16 32); fi
    for width in "${widths[@]}"; do
        prefix="$name-"
        if (( width )); then
            export INTEL_SIMD_DEBUG="cs$width"
            prefix="$name-$width-"
        fi
        if [[ ${1:-} == --offline ]]; then
            audit_stage1 "$exe" "$prefix"
            "$exe" --offline "$lib"
        else
            run_stage1 "$exe" "$lib" "$prefix"
        fi
    done
done
