#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
source "$(dirname "$0")/stage1_common.sh"
for kernel in vec_add stack_switch dispatch; do
    xcrun -sdk macosx metal -Wall -Wextra -Werror -c "native-metal/tests/$kernel.metal" -o "$out/$kernel.air"
    xcrun -sdk macosx metallib "$out/$kernel.air" -o "$out/$kernel.metallib"
done

clang "${flags[@]}" native-metal/tests/test_metallib.c "${objs[@]}" -o "$out/test_metallib"
clang "${flags[@]}" "${includes[@]}" -c native-metal/compiler/air_to_intel.c -o "$out/air_to_intel.o"
clang "${flags[@]}" "${includes[@]}" -c native-metal/compiler/air_render.c -o "$out/air_render.o"
objs+=("$out/air_to_intel.o" "$out/air_render.o")
clang "${flags[@]}" native-metal/tests/test_air_compile.c "${objs[@]}" "${libs[@]}" -o "$out/test_air_compile"
clang "${flags[@]}" "${includes[@]}" native-metal/xe_submit/vec_add_live.c "${objs[@]}" "${libs[@]}" -framework IOKit -o "$out/vec_add_live"
"$out/test_metallib" "$out/vec_add.metallib"
"$out/test_air_compile" "$out/vec_add.metallib"
"$out/test_air_compile" "$out/stack_switch.metallib" stack_switch
"$out/vec_add_live" --check-dispatch "$out/dispatch.metallib"
if [[ ${1:-} == --offline ]]; then
    audit_stage1 "$out/vec_add_live" compute-
    exit 0
fi
run_stage1 "$out/vec_add_live" "$out/vec_add.metallib" ""
run_stage1 "$out/vec_add_live" "$out/stack_switch.metallib" stack- --stack
run_stage1 "$out/vec_add_live" "$out/dispatch.metallib" dispatch- --dispatch
