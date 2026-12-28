#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
if (( $# )) && [[ $# != 1 || $1 != --offline ]]; then
    echo "Usage: $0 [--offline]" >&2
    exit 2
fi
NM_VALIDATE=1
source "$(dirname "$0")/stage1_common.sh"
"${cc[@]}" "${flags[@]}" "${includes[@]}" -c native-metal/compiler/air_render.c -o "$out/wave12.o"
for name in slm_reduce vbuf_scissor quartzcore_fx; do
    lib=/System/Library/Frameworks/QuartzCore.framework/Resources/default.metallib
    if [[ $name != quartzcore_fx ]]; then
        xcrun -sdk macosx metal -Wall -Wextra -Werror -c "native-metal/tests/$name.metal" -o "$out/$name.air"
        lib="$out/$name.metallib"
        xcrun -sdk macosx metallib "$out/$name.air" -o "$lib"
    fi
    extra=(-framework IOSurface -framework CoreFoundation)
    if [[ $name == slm_reduce ]]; then extra=(native-metal/compiler/air_to_intel.c); fi
    exe="$out/${name}_live"
    stage_build "${flags[@]}" "${includes[@]}" "native-metal/xe_submit/${name}_live.c" "${extra[@]}" \
        "$out/wave12.o" "${objs[@]}" "${libs[@]}" -framework IOKit -o "$exe"
    if [[ ${1:-} == --offline ]]; then
        audit_stage1 "$exe" "$name-"
        "$exe" --offline "$lib"
    else
        run_stage1 "$exe" "$lib" "$name-"
    fi
done
