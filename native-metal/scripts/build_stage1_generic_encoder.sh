#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
fast=0
if [[ ${1:-} == --offline && ${2:-} == --fast && $# == 2 ]]; then
    fast=1
elif (( $# )) && [[ $# != 1 || $1 != --offline ]]; then
    exit 2
fi
NM_VALIDATE=1
source "$(dirname "${BASH_SOURCE[0]}")/stage1_common.sh"
exe="$out/generic"
if [[ ${NM_GENERIC_V2:-0} == 1 ]]; then
    exe="$exe-v2"
    flags+=(-DNM_GENERIC_V2)
fi
src=(native-metal/{air/{air_bc,metallib},compiler/{air_render,air_to_intel},xe_submit/generic_encoder,tests/generic_live}.c)
link=("${libs[@]}" -framework IOKit -framework IOSurface -framework CoreFoundation)
stage_build "${flags[@]}" "${includes[@]}" "${src[@]}" "${link[@]}" -o "$exe"
lib="$exe.metallib"
air=("$exe.air")
# Give each local entry a fresh name after the encoder has been built.
export NM_TEST_TAG="nm_${RANDOM}_$$_"
sed -E "s/ (weighted|channels|project|overlay|planes|split)\(/ ${NM_TEST_TAG}\1(/" \
    native-metal/tests/generic.metal > "$exe.metal"
if [[ ${NM_GENERIC_V2:-0} == 1 ]]; then
    xcrun -sdk macosx metal -Wall -Wextra -Werror -c native-metal/tests/generic_v2.metal \
        -Dfetch="${NM_TEST_TAG}fetch" -Dshade="${NM_TEST_TAG}shade" -Dreduce="${NM_TEST_TAG}reduce" \
        -Dcover="${NM_TEST_TAG}cover" -Dmixed="${NM_TEST_TAG}mixed" -o "$exe-v2.air"
    xcrun -sdk macosx metal -Wall -Wextra -Werror -c native-metal/tests/generic_v2.metal \
        -DEIGHT -Dfetch="${NM_TEST_TAG}fetch8" -Dshade="${NM_TEST_TAG}shade8" \
        -Dreduce="${NM_TEST_TAG}reduce32" -o "$exe-eight.air"
    air+=("$exe-v2.air" "$exe-eight.air")
fi
xcrun -sdk macosx metal -Wall -Wextra -Werror -c "$exe.metal" -o "$exe.air"
xcrun -sdk macosx metallib "${air[@]}" -o "$lib"
frameworks=(/System/Library/PrivateFrameworks/SkyLight.framework/Resources/SkyLightShaders.air64.metallib
            /System/Library/Frameworks/QuartzCore.framework/Resources/default.metallib)
audit_stage1 "$exe" generic-
if (( fast )); then
    "$exe" --offline "${frameworks[@]}" "$lib"
else
    stage_build "${flags[@]}" "${includes[@]}" -fsanitize=address,undefined -fno-sanitize-recover=all \
        "${src[@]}" "${link[@]}" -o "$exe-checked"
    "$exe-checked" --offline "${frameworks[@]}" "$lib"
    leaks --atExit -- "$exe" --offline "${frameworks[@]}" "$lib"
fi
if [[ ${1:-} != --offline ]]; then
    run_stage1 "$exe" "$lib" generic- --live "${frameworks[@]}"
fi
