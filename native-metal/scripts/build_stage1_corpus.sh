#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
NM_VALIDATE=1
source "$(dirname "$0")/stage1_common.sh"
clang "${flags[@]}" "${includes[@]}" native-metal/compiler/{air_render,air_to_intel}.c \
    native-metal/tests/test_quartzcore_corpus.c "${objs[@]}" "${libs[@]}" -o "$out/quartzcore"
audit_stage1 "$out/quartzcore" quartzcore-
"$out/quartzcore" | tee "$out/quartzcore.log"

"$out/quartzcore" /System/Library/PrivateFrameworks/CoreUI.framework/Resources/*.metallib | tee "$out/coreui.log"
# The *_bin archives have no direct AIR64 slice.
coreimage=()
for file in /System/Library/Frameworks/CoreImage.framework/Resources/*.metallib; do
    [[ $file == *_bin.metallib ]] || coreimage+=("$file")
done
"$out/quartzcore" "${coreimage[@]}" | tee "$out/coreimage.log"
