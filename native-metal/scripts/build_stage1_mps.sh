#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
NM_VALIDATE=1
unset NM_VISIBLE_METALLIB NM_CHECK_UNLINKED NM_DYNAMIC
source "$(dirname "$0")/stage1_common.sh"
stage_build "${flags[@]}" "${includes[@]}" native-metal/compiler/{air_render,air_to_intel}.c \
    native-metal/tests/test_quartzcore_corpus.c "${objs[@]}" "${libs[@]}" -o "$out/mps"
audit_stage1 "$out/mps" mps-
files=(/System/Library/Frameworks/MetalPerformanceShaders.framework/Frameworks/*.framework/Resources/*.metallib)
[[ ${#files[@]} == 7 ]]
if [[ -n ${NM_MPS_RETRY:-} ]]; then
    [[ $NM_MPS_RETRY =~ ^,([1-9][0-9]*,)+$ ]]
    NM_MPS=1 "$out/mps" "${files[@]}"
    exit
fi
unset NM_MPS_RETRY
log=${NM_MPS_LOG:-$out/mps.log}
# The child owns the per-entry alarms. Bound the entire process group too.
NM_MPS=1 python3 - "$out/mps" "${files[@]}" > "$log" <<'PYSCAN'
import os, signal, subprocess, sys, time

start = time.monotonic()
scan = subprocess.Popen(sys.argv[1:], start_new_session=True)
try:
    status = scan.wait(timeout=179)
finally:
    try:
        os.killpg(scan.pid, signal.SIGKILL)
    except ProcessLookupError:
        pass
    scan.wait()
    print(f"Seven-library scan {time.monotonic()-start:.2f}s", file=sys.stderr)
sys.exit(status)
PYSCAN
tail -12 "$log"
python3 native-metal/tests/check_mps.py "$log" ${NM_MPS_BASELINE:+"$NM_MPS_BASELINE"}
