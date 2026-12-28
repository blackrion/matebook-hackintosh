#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
if (( $# )) && [[ $# != 1 || $1 != --offline ]]; then
    echo "Usage: $0 [--offline]" >&2
    exit 2
fi
NM_VALIDATE=1
source "$(dirname "$0")/stage1_common.sh"
lib=/System/Library/PrivateFrameworks/SkyLight.framework/Resources/SkyLightShaders.air64.metallib
stage_build "${flags[@]}" "${includes[@]}" native-metal/compiler/air_render.c native-metal/xe_submit/skylight_blur_live.c \
    "${objs[@]}" "${libs[@]}" -framework IOKit -framework IOSurface -framework CoreFoundation -o "$out/skylight_blur_live"
if [[ ${1:-} == --offline ]]; then
    audit_stage1 "$out/skylight_blur_live" skylight_blur-
    "$out/skylight_blur_live" --offline "$lib"
else
    run_stage1 "$out/skylight_blur_live" "$lib" skylight_blur-
fi
