#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
source "$(dirname "$0")/stage1_common.sh"
xcrun -sdk macosx metal -c native-metal/tests/vec_add.metal -o "$out/vec_add.air"
xcrun -sdk macosx metallib "$out/vec_add.air" -o "$out/vec_add.metallib"

clang "${flags[@]}" native-metal/tests/test_metallib.c "${objs[@]}" -o "$out/test_metallib"
clang "${flags[@]}" "${includes[@]}" -c native-metal/compiler/air_to_intel.c -o "$out/air_to_intel.o"
objs+=("$out/air_to_intel.o")
clang "${flags[@]}" native-metal/tests/test_air_compile.c "${objs[@]}" "${libs[@]}" -o "$out/test_air_compile"
clang "${flags[@]}" "${includes[@]}" native-metal/xe_submit/vec_add_live.c "${objs[@]}" "${libs[@]}" -framework IOKit -o "$out/vec_add_live"
"$out/test_metallib" "$out/vec_add.metallib"
"$out/test_air_compile" "$out/vec_add.metallib"
run_stage1 "$out/vec_add_live" "$out/vec_add.metallib" ""
