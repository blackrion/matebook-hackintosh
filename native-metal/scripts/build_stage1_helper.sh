#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
NM_VALIDATE=1
source "$(dirname "$0")/stage1_common.sh"
xcrun -sdk macosx metal -Wall -Wextra -Werror -c native-metal/tests/helper_blur.metal -o "$out/blur.air"
xcrun -sdk macosx metallib "$out/blur.air" -o "$out/blur.metallib"
stage_build "${flags[@]}" "${includes[@]}" native-metal/compiler/air_render.c \
    native-metal/tests/test_helper_live.c "${objs[@]}" "${libs[@]}" \
    -framework IOKit -framework IOSurface -framework CoreFoundation -o "$out/helper_live"
"$out/helper_live" "$out/blur.metallib" --offline
if [[ ${1:-} == --offline ]]; then
    audit_stage1 "$out/helper_live" helper-
    exit 0
fi
run_stage1 "$out/helper_live" "$out/blur.metallib" helper-
