#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
NM_VALIDATE=1
source "$(dirname "$0")/stage1_common.sh"
library=/System/Library/Frameworks/MetalPerformanceShaders.framework/Frameworks/MPSNeuralNetwork.framework/Resources/default.metallib
stage_build "${flags[@]}" "${includes[@]}" native-metal/compiler/{air_render,air_to_intel}.c \
    native-metal/xe_submit/vec_add_live.c "${objs[@]}" "${libs[@]}" -framework IOKit -o "$out/mps_live"
for mode in copy fill; do
    run_stage1 "$out/mps_live" "$library" "mps-$mode-" "--mps-$mode"
done
