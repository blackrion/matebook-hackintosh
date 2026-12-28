#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
if (( $# )) && [[ $# != 1 || $1 != --fast ]]; then exit 2; fi
NM_VALIDATE=1
source "$(dirname "${BASH_SOURCE[0]}")/stage1_common.sh"
dir=$(mktemp -d "$out/lowering.XXXXXX")
trap 'rm -rf "$dir"' EXIT
python3 native-metal/tests/mps_air.py "$dir"
build=("${flags[@]}" "${includes[@]}" native-metal/{air/{air_bc,metallib},compiler/{air_render,air_to_intel},tests/test_mps_lowering}.c "${libs[@]}")
stage_build "${build[@]}" -o "$dir/test"
audit_stage1 "$dir/test" lowering-
if [[ ${1:-} == --fast ]]; then
    "$dir/test" "$dir"/{mask,freeze,unbounded,tensor-slice,fixed-textures,nested-targets,guarded-loop,switch-joins}.bc
    exit
fi
stage_build "${build[@]}" -fsanitize=address,undefined -fno-sanitize-recover=all -o "$dir/checked"
"$dir/checked" "$dir"/*.bc
leaks --atExit -- "$dir/test" "$dir"/*.bc
