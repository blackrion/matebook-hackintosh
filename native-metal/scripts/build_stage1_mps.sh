#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
NM_VALIDATE=1
unset NM_VISIBLE_METALLIB NM_CHECK_UNLINKED NM_DYNAMIC
source "$(dirname "$0")/stage1_common.sh"
clang "${flags[@]}" "${includes[@]}" native-metal/compiler/{air_render,air_to_intel}.c \
    native-metal/tests/test_quartzcore_corpus.c "${objs[@]}" "${libs[@]}" -o "$out/mps"
audit_stage1 "$out/mps" mps-
files=(/System/Library/Frameworks/MetalPerformanceShaders.framework/Frameworks/*.framework/Resources/*.metallib)
[[ ${#files[@]} == 7 ]]
log=${NM_MPS_LOG:-$out/mps.log}
NM_MPS=1 "$out/mps" "${files[@]}" > "$log"
tail -12 "$log"
python3 native-metal/tests/check_mps.py "$log" ${NM_MPS_BASELINE:+"$NM_MPS_BASELINE"}
