#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
NM_VALIDATE=1
source "$(dirname "$0")/stage1_common.sh"
library=/System/Library/Frameworks/MetalPerformanceShaders.framework/Frameworks/MPSMatrix.framework/Resources/default.metallib
stage_build "${flags[@]}" "${includes[@]}" native-metal/compiler/{air_render,air_to_intel}.c \
    native-metal/xe_submit/vec_add_live.c "${objs[@]}" "${libs[@]}" -framework IOKit -o "$out/mps_lu"
run_stage1 "$out/mps_lu" "$library" mps-lu- --mps-lu
stage_build "${flags[@]}" "${includes[@]}" native-metal/compiler/air_render.c native-metal/xe_submit/yuv_live.c \
    "${objs[@]}" "${libs[@]}" -framework IOKit -framework IOSurface -framework CoreFoundation -o "$out/yuv"
for mode in nv12 p010; do
    ten=0
    if [[ $mode == p010 ]]; then ten=1; fi
    xcrun -sdk macosx metal -Wall -Wextra -Werror -DP010=$ten -c native-metal/tests/yuv.metal -o "$out/$mode.air"
    xcrun -sdk macosx metallib "$out/$mode.air" -o "$out/$mode.metallib"
    run_stage1 "$out/yuv" "$out/$mode.metallib" "$mode-" "$mode"
done
