#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
NM_VALIDATE=1
source "$(dirname "$0")/stage1_common.sh"
lib=/System/Library/PrivateFrameworks/SkyLight.framework/Resources/SkyLightShaders.air64.metallib
stage_build "${flags[@]}" "${includes[@]}" native-metal/compiler/air_render.c native-metal/xe_submit/skylight_live.c \
    "${objs[@]}" "${libs[@]}" -framework IOKit -framework IOSurface -framework CoreFoundation -o "$out/skylight_live"
if [[ ${1:-} == --offline ]]; then
    audit_stage1 "$out/skylight_live" sky-
    "$out/skylight_live" --offline "$lib"
else
    run_stage1 "$out/skylight_live" "$lib" sky-
fi
