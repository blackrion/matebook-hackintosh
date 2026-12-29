#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
NM_VALIDATE=1
source "$(dirname "$0")/stage1_common.sh"
b=$(PYTHONPATH=native-metal/scripts python3 -B -c 'from mesa_brw import locate; print(locate(True))')
p=$(mktemp -d "$out/profile.XXXXXX")
trap 'rm -rf "$p"' EXIT
python3 native-metal/scripts/profile_mps.py "$b" "$p"
(
    cd "$b"
    pids=()
    for file in brw_nir.c brw_shader.cpp brw_compile_cs.cpp; do
        compiler=("${cc[@]}")
        if [[ $file == *.cpp ]]; then compiler=("${cxx[@]}"); fi
        queue_stage_job "${compiler[@]}" -isysroot "$sdk" "@$p/$file.rsp" -c "$p/$file" -o "$p/$file.o"
    done
    wait_stage_jobs
)
stage_build "${flags[@]}" "${includes[@]}" -Inative-metal/{tests,compiler} native-metal/compiler/air_render.c \
    "$p"/{air_to_intel,test_quartzcore_corpus}.c "$p"/*.o "${objs[@]}" "${libs[@]}" -o "$p/mps"
NM_MPS=1 "$p/mps" /System/Library/Frameworks/MetalPerformanceShaders.framework/Frameworks/*.framework/Resources/*.metallib
