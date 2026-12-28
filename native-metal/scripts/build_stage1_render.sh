#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
source "$(dirname "$0")/stage1_common.sh"
xcrun -sdk macosx metal -c native-metal/tests/tri_render.metal -o "$out/tri.air"
xcrun -sdk macosx metallib "$out/tri.air" -o "$out/tri.metallib"
"${cc[@]}" "${flags[@]}" "${includes[@]}" -c native-metal/compiler/air_render.c -o "$out/air_render.o"
stage_build "${flags[@]}" "${includes[@]}" native-metal/xe_submit/render_tri_live.c \
    "$out/air_render.o" "${objs[@]}" "${libs[@]}" -framework IOKit -framework IOSurface -framework CoreFoundation -o "$out/render_tri_live"
run_stage1 "$out/render_tri_live" "$out/tri.metallib" render-
