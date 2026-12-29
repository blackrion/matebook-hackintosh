#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
NM_VALIDATE=1
source "$(dirname "${BASH_SOURCE[0]}")/stage1_common.sh"
pids=()
for kernel in vec_add stack_switch; do
    queue_stage_job xcrun -sdk macosx metal -Wall -Wextra -Werror -c "native-metal/tests/$kernel.metal" -o "$out/$kernel.air"
done
wait_stage_jobs
for kernel in vec_add stack_switch; do
    xcrun -sdk macosx metallib "$out/$kernel.air" -o "$out/$kernel.metallib"
done

stage_build "${flags[@]}" native-metal/tests/test_metallib.c "${objs[@]}" -o "$out/test_metallib"
compile_objects "$out" native-metal/compiler/{air_to_intel,air_render}.c
stage_build "${flags[@]}" native-metal/tests/test_air_compile.c "${objs[@]}" "${libs[@]}" -o "$out/test_air_compile"
"$out/test_metallib" "$out/vec_add.metallib"
"$out/test_air_compile" "$out/vec_add.metallib"
"$out/test_air_compile" "$out/stack_switch.metallib" stack_switch
