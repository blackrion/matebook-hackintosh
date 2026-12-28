#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
NM_STAGE_DIR=$(mktemp -d /tmp/native-metal-fast.XXXXXX)
trap 'rm -rf "$NM_STAGE_DIR"' EXIT
NM_VALIDATE=1
source "$(dirname "$0")/stage1_common.sh"

# Prepare Mesa and the two parser objects once. Each independent suite
# inherits these read-only in its own shell, including private flags/traps.
suites=(compute mps_lowering generic_encoder generic_v3 generic_v4 mps)
width=$jobs
if (( width > ${#suites[@]} )); then width=${#suites[@]}; fi
jobs=$((jobs / width))
run_suite() {
    local name=$1
    out="$NM_STAGE_DIR/$name"
    mkdir "$out"
    case $name in
        compute) source native-metal/scripts/build_stage1_compute.sh --offline ;;
        mps_lowering) source native-metal/scripts/build_stage1_mps_lowering.sh --fast ;;
        mps) NM_STAGE_DIR="$out" JOBS="$jobs" python3 -B native-metal/tests/mps_air.py --fast ;;
        *)
            if [[ $name == generic_encoder ]]; then export NM_GENERIC_V2=1; fi
            source "native-metal/scripts/build_stage1_$name.sh" --offline --fast ;;
    esac
}
pids=()
for suite in "${suites[@]}"; do
    run_suite "$suite" &
    pids+=("$!")
    if (( ${#pids[@]} == width )); then
        wait_stage_jobs
    fi
done
wait_stage_jobs
