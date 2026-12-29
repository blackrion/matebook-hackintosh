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
exe="$out/generic-v4"
xcrun -sdk macosx metal -Wall -Wextra -Werror -c native-metal/tests/generic_v4.metal -o "$exe.air"
xcrun -sdk macosx metallib "$exe.air" -o "$exe.metallib"
build=("${flags[@]}" "${includes[@]}" native-metal/{air/{air_bc,metallib},compiler/{air_render,air_to_intel},xe_submit/generic_encoder,tests/generic_v4}.c
    "${libs[@]}")
stage_build "${build[@]}" -o "$exe"
audit_stage1 "$exe" generic-v4-
if (( fast )); then
    "$exe" --offline "$exe.metallib"
else
    stage_build "${build[@]}" -fsanitize=address,undefined -fno-sanitize-recover=all -o "$exe-checked"
    "$exe-checked" --offline "$exe.metallib"
    leaks --atExit -- "$exe" --offline "$exe.metallib"
fi
