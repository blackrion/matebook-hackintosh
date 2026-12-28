#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
NM_VALIDATE=1
unset NM_VISIBLE_METALLIB NM_CHECK_UNLINKED NM_DYNAMIC NM_MPS
source "$(dirname "$0")/stage1_common.sh"
stage_build "${flags[@]}" "${includes[@]}" native-metal/compiler/{air_render,air_to_intel}.c \
    native-metal/tests/test_quartzcore_corpus.c "${objs[@]}" "${libs[@]}" -o "$out/quartzcore"
audit_stage1 "$out/quartzcore" quartzcore-
"$out/quartzcore" | tee "$out/quartzcore.log"

"$out/quartzcore" /System/Library/PrivateFrameworks/CoreUI.framework/Resources/*.metallib | tee "$out/coreui.log"
# The *_bin archives have no direct AIR64 slice.
coreimage=()
for file in /System/Library/Frameworks/CoreImage.framework/Resources/*.metallib; do
    [[ $file == *_bin.metallib ]] || coreimage+=("$file")
done
NM_CHECK_UNLINKED=1 "$out/quartzcore" "${coreimage[@]}" | tee "$out/coreimage-unlinked.log"
xcrun -sdk macosx metal -Wall -Wextra -Werror -c native-metal/tests/visible.metal -o "$out/visible.air"
xcrun -sdk macosx metallib "$out/visible.air" -o "$out/visible.metallib"
NM_VISIBLE_METALLIB="$out/visible.metallib" "$out/quartzcore" "${coreimage[@]}" | tee "$out/coreimage.log"
NM_DYNAMIC=1 NM_VISIBLE_METALLIB="$out/visible.metallib" "$out/quartzcore" "${coreimage[@]}" | tee "$out/coreimage-dynamic.log"
