#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
entry=()
if [[ ${1:-} == --entry && $# -ge 3 ]]; then entry=("$2"); shift 2; fi
if (( $# < 1 || $# > 2 )); then
    echo "usage: $0 [--entry name] input.{metal,air,metallib} [other]" >&2
    exit 2
fi
origin=$PWD
NM_STAGE_DIR=$(mktemp -d /tmp/native-metal-dump.XXXXXX)
trap 'rm -rf "$NM_STAGE_DIR"' EXIT
NM_VALIDATE=1
source "$(dirname "$0")/stage1_common.sh" >&2
stage_build "${flags[@]}" "${includes[@]}" -DNM_DUMP_3LAYER \
    native-metal/compiler/{air_render,air_to_intel}.c native-metal/tests/dump_3layer.c \
    "${objs[@]}" "${libs[@]}" -o "$out/dump"
audit_stage1 "$out/dump" dump- >&2

dump() (
    local file=$1 work=$2
    [[ $file == /* ]] || file="$origin/$file"
    mkdir "$work"
    cd "$work"
    case $file in
        *.metal) xcrun -sdk macosx metal -Wall -Wextra -Werror -c "$file" -o input.air
                 file="$work/input.air" ;;
        *.air|*.metallib) ;;
        *) echo "Unsupported input: $file" >&2; exit 2 ;;
    esac
    if [[ $file == *.air ]]; then
        xcrun -sdk macosx metallib "$file" -o input.metallib
        file="$work/input.metallib"
    fi
    export MDA_OUTPUT_DIR=.
    unset MDA_PREFIX MDA_FILTER
    if [[ ${NM_DUMP_LEAKS:-0} == 1 ]]; then
        leaks --atExit -- "$out/dump" "$file" ${entry[@]+"${entry[@]}"} >&2
    else
        "$out/dump" "$file" ${entry[@]+"${entry[@]}"} >&2
    fi
    for dir in ??????/; do
        echo "=== ${dir%/} Layer 1 AIR ==="
        xcrun air-opt -S "$dir/input.bc" -o - | sed '/^; ModuleID =/d'
        for phase in before after; do
            echo "=== Layer 2 NIR $phase ==="
            cat "$dir/$phase.nir"
        done
        # Keep only the last optimizer snapshot per SIMD width.
        python3 - "$dir/shader.mda.tar" <<'PYBRW'
import sys, tarfile
from pathlib import PurePosixPath
with tarfile.open(sys.argv[1]) as archive:
    last = {}
    for member in archive:
        stage = PurePosixPath(member.name).parent.name
        if stage.startswith("BRW") and member.size:
            last[stage] = member
    if not last:
        sys.exit("Missing BRW instructions")
    for stage, member in sorted(last.items()):
        print(f"=== Layer 3 {stage} IR ===")
        print(archive.extractfile(member).read().decode())
PYBRW
        echo "=== Layer 3 Xe-LPG EU ==="
        cat "$dir/eu.txt"
    done
)
if (( $# == 1 )); then
    dump "$1" "$out/a"
else
    dump "$1" "$out/a" > "$out/left"
    dump "$2" "$out/b" > "$out/right"
    diff -u -L "$1" -L "$2" "$out/left" "$out/right" || [[ $? == 1 ]]
fi
