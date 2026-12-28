#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
if (( $# )) && [[ $# != 1 || $1 != --offline ]]; then
    echo "Usage: $0 [--offline]" >&2
    exit 2
fi
NM_VALIDATE=1
source "$(dirname "$0")/stage1_common.sh"
xcrun -sdk macosx metal -Wall -Wextra -Werror -c native-metal/tests/stencil_mask.metal -o "$out/stencil.air"
xcrun -sdk macosx metallib "$out/stencil.air" -o "$out/stencil.metallib"
"${cc[@]}" "${flags[@]}" "${includes[@]}" -c native-metal/compiler/air_render.c -o "$out/wave14.o"
for name in bcs_blit stencil quartzcore_glass; do
    lib="$out/stencil.metallib"
    if [[ $name == quartzcore_glass ]]; then
        lib=/System/Library/Frameworks/QuartzCore.framework/Resources/default.metallib
    fi
    exe="$out/${name}_live"
    stage_build "${flags[@]}" "${includes[@]}" "native-metal/xe_submit/${name}_live.c" \
        "$out/wave14.o" "${objs[@]}" "${libs[@]}" -framework IOKit -framework IOSurface -framework CoreFoundation -o "$exe"
    if [[ ${1:-} == --offline ]]; then
        audit_stage1 "$exe" "$name-"
        "$exe" --offline "$lib"
    else
        run_stage1 "$exe" "$lib" "$name-"
    fi
done
