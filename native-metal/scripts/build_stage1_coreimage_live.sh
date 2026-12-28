#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
NM_VALIDATE=1
source "$(dirname "$0")/stage1_common.sh"
library=/System/Library/Frameworks/CoreImage.framework/Resources/default.metallib
dir="${NM_ISA_DIR:-$out/coreimage-isa-$UID}"
mkdir -p -m 700 "$dir"
stage_build "${flags[@]}" "${includes[@]}" native-metal/compiler/{air_render,air_to_intel,isa_cache}.c \
    native-metal/xe_submit/coreimage_live.c "${objs[@]}" "${libs[@]}" \
    -framework IOKit -framework IOSurface -framework CoreFoundation -o "$out/coreimage_live"
unset NM_CI_OFFLINE
for mode in buffer texture; do
    if [[ ${1:-} == --offline ]]; then
        audit_stage1 "$out/coreimage_live" "ci-$mode-"
        NM_CI_OFFLINE=1 "$out/coreimage_live" "$mode" "$dir" "$library"
    else
        run_stage1 "$out/coreimage_live" "$library" "ci-$mode-" "$mode" "$dir"
    fi
done
