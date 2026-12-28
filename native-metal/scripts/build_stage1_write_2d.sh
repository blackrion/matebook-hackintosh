#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
NM_VALIDATE=1
source "$(dirname "$0")/stage1_common.sh"
xcrun -sdk macosx metal -Wall -Wextra -Werror -c native-metal/tests/write_2d.metal -o "$out/write_2d.air"
xcrun -sdk macosx metallib "$out/write_2d.air" -o "$out/write_2d.metallib"
stage_build "${flags[@]}" "${includes[@]}" native-metal/compiler/{air_render,air_to_intel}.c \
    native-metal/xe_submit/write_2d_live.c "${objs[@]}" "${libs[@]}" \
    -framework IOKit -framework IOSurface -framework CoreFoundation -o "$out/write_2d"
if [[ ${1:-} == --offline ]]; then
    audit_stage1 "$out/write_2d" write_2d-
    "$out/write_2d" --offline "$out/write_2d.metallib"
else
    run_stage1 "$out/write_2d" "$out/write_2d.metallib" write_2d-
fi
