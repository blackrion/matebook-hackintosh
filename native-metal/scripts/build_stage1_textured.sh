#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
source "$(dirname "$0")/stage1_common.sh"
xcrun -sdk macosx metal -c native-metal/tests/tex_blend.metal -o "$out/tex.air"
xcrun -sdk macosx metallib "$out/tex.air" -o "$out/tex.metallib"
"${cc[@]}" "${flags[@]}" "${includes[@]}" -c native-metal/compiler/air_render.c -o "$out/air_render.o"
stage_build "${flags[@]}" "${includes[@]}" native-metal/xe_submit/render_tri_live.c \
    "$out/air_render.o" "${objs[@]}" "${libs[@]}" -framework IOKit -framework IOSurface -framework CoreFoundation -o "$out/render_tex_live"
python3 native-metal/tests/test_textured.py "$out/render_tex_live" "$out/tex.metallib"
run_stage1 "$out/render_tex_live" "$out/tex.metallib" textured- --textured
