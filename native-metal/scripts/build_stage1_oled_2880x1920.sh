#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
NM_VALIDATE=1
source "$(dirname "$0")/stage1_common.sh"
library=/System/Library/Frameworks/MetalPerformanceShaders.framework/Frameworks/MPSMatrix.framework/Resources/default.metallib
stage_build "${flags[@]}" "${includes[@]}" native-metal/compiler/{air_render,air_to_intel}.c \
    native-metal/xe_submit/vec_add_live.c "${objs[@]}" "${libs[@]}" -framework IOKit -o "$out/mps_update"
run_stage1 "$out/mps_update" "$library" mps-update- --mps-update
for mode in oled yuv; do
    opts=(-DNM_OLED -DP010=1)
    if [[ $mode == oled ]]; then opts+=(-DNM_COMPOSE); fi
    exe="$out/oled-$mode"
    stage_build "${flags[@]}" "${includes[@]}" "${opts[@]}" native-metal/compiler/air_render.c \
        "native-metal/xe_submit/${mode}_live.c" "${objs[@]}" "${libs[@]}" \
        -framework IOKit -framework IOSurface -framework CoreFoundation -o "$exe"
    xcrun -sdk macosx metal -Wall -Wextra -Werror "${opts[@]}" -c native-metal/tests/yuv.metal -o "$exe.air"
    xcrun -sdk macosx metallib "$exe.air" -o "$exe.metallib"
    args=()
    if [[ $mode == yuv ]]; then args=(p010); fi
    run_stage1 "$exe" "$exe.metallib" "oled-$mode-" ${args[@]+"${args[@]}"}
done
