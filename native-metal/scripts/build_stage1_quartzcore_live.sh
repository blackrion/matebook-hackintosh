#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
NM_VALIDATE=1
source "$(dirname "$0")/stage1_common.sh"
lib=/System/Library/Frameworks/QuartzCore.framework/Resources/default.metallib
stage_build "${flags[@]}" "${includes[@]}" native-metal/compiler/air_render.c native-metal/xe_submit/quartzcore_live.c \
    "${objs[@]}" "${libs[@]}" -framework IOKit -framework IOSurface -framework CoreFoundation -o "$out/quartzcore_live"
if [[ ${1:-} == --offline ]]; then
    audit_stage1 "$out/quartzcore_live" qc-
    "$out/quartzcore_live" --offline "$lib"
else
    run_stage1 "$out/quartzcore_live" "$lib" qc-
fi
