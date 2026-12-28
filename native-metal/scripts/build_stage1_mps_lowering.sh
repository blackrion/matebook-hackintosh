#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
NM_VALIDATE=1
source "$(dirname "$0")/stage1_common.sh"
dir=$(mktemp -d "$out/lowering.XXXXXX")
trap 'rm -rf "$dir"' EXIT
python3 native-metal/tests/mps_air.py "$dir"
build=("${flags[@]}" "${includes[@]}" native-metal/{air/{air_bc,metallib},compiler/{air_render,air_to_intel},tests/test_mps_lowering}.c "${libs[@]}")
clang "${build[@]}" -o "$dir/test"
audit_stage1 "$dir/test" lowering-
clang "${build[@]}" -fsanitize=address,undefined -fno-sanitize-recover=all -o "$dir/checked"
"$dir/checked" "$dir"/*.bc
leaks --atExit -- "$dir/test" "$dir"/*.bc
