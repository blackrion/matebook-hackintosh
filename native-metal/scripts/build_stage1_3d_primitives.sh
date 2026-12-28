#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
if (( $# )) && [[ $# != 1 || $1 != --offline ]]; then
    echo "Usage: $0 [--offline]" >&2
    exit 2
fi
NM_VALIDATE=1
source "$(dirname "$0")/stage1_common.sh"
xcrun -sdk macosx metal -Wall -Wextra -Werror -c native-metal/tests/primitives.metal -o "$out/primitives.air"
lib="$out/primitives.metallib"
xcrun -sdk macosx metallib "$out/primitives.air" -o "$lib"
stage_build "${flags[@]}" "${includes[@]}" native-metal/compiler/air_render.c native-metal/xe_submit/primitives_live.c \
    "${objs[@]}" "${libs[@]}" -framework IOKit -framework IOSurface -framework CoreFoundation -o "$out/primitives_live"
if [[ ${1:-} == --offline ]]; then
    audit_stage1 "$out/primitives_live" primitives-
    "$out/primitives_live" --offline "$lib"
else
    run_stage1 "$out/primitives_live" "$lib" primitives-
fi
