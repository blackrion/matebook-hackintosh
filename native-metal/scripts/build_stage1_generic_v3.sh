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
export NM_TEST_TAG="nm_${RANDOM}_$$_"
src=(native-metal/{air/{air_bc,metallib},compiler/{air_render,air_to_intel},xe_submit/generic_encoder,tests/generic_v3}.c)
link=("${libs[@]}" -framework IOKit -framework IOSurface -framework CoreFoundation)
metal() {
    queue_stage_job xcrun -sdk macosx metal -Wall -Wextra -Werror -c "native-metal/tests/$1.metal" -o "$exe-$2.air" "${@:3}"
    air+=("$exe-$2.air")
}
for mode in desktop oled; do
    exe="$out/generic-v3-$mode"
    pids=()
    air=()
    opts=()
    if [[ $mode == oled ]]; then
        opts=(-DNM_OLED -DNM_COMPOSE)
    else
        metal generic_v3 paint -Dpaint="${NM_TEST_TAG}paint" -Dunpack="${NM_TEST_TAG}unpack"
        metal msaa4x edge -Dedge_vs="${NM_TEST_TAG}edge_vs" -Dedge_fs="${NM_TEST_TAG}edge_fs" \
            -Dresolve_vs="${NM_TEST_TAG}resolve_vs" -Dresolve_fs="${NM_TEST_TAG}resolve_fs"
        metal yuv p010 -DP010=1 -Dyuv_vs="${NM_TEST_TAG}p010_vs" -Dyuv_fs="${NM_TEST_TAG}p010_fs"
    fi
    metal yuv yuv ${opts[@]+"${opts[@]}"} -Dyuv_vs="${NM_TEST_TAG}yuv_vs" -Dyuv_fs="${NM_TEST_TAG}yuv_fs"
    wait_stage_jobs
    xcrun -sdk macosx metallib "${air[@]}" -o "$exe.metallib"
    build=("${flags[@]}" "${includes[@]}" ${opts[@]+"${opts[@]}"} "${src[@]}" "${link[@]}")
    stage_build "${build[@]}" -o "$exe"
    audit_stage1 "$exe" "generic-v3-$mode-"
    if (( fast )); then
        "$exe" --offline "$exe.metallib"
    else
        stage_build "${build[@]}" -fsanitize=address,undefined -fno-sanitize-recover=all -o "$exe-checked"
        "$exe-checked" --offline "$exe.metallib"
        leaks --atExit -- "$exe" --offline "$exe.metallib"
    fi
done
if [[ ${1:-} != --offline ]]; then
    for mode in desktop oled; do
        exe="$out/generic-v3-$mode"
        run_stage1 "$exe" "$exe.metallib" "generic-v3-$mode-" --live
    done
fi
