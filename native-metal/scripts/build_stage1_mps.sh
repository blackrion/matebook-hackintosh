#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
NM_VALIDATE=1
unset NM_VISIBLE_METALLIB NM_CHECK_UNLINKED
source "$(dirname "$0")/stage1_common.sh"
clang "${flags[@]}" "${includes[@]}" native-metal/compiler/{air_render,air_to_intel}.c \
    native-metal/tests/test_quartzcore_corpus.c "${objs[@]}" "${libs[@]}" -o "$out/mps"
audit_stage1 "$out/mps" mps-
files=(/System/Library/Frameworks/MetalPerformanceShaders.framework/Frameworks/*.framework/Resources/*.metallib)
[[ ${#files[@]} == 7 ]]
NM_MPS=1 "$out/mps" "${files[@]}" > "$out/mps.log"
tail -12 "$out/mps.log"
# Pin the 25G342 census and minimum coverage. Preserve all diagnostics above.
awk '
    /^CS AIR=/ {
        split($2, air, /[=\/]/)
        split($3, nir, /[=\/]/)
        split($4, isa, /[=\/]/)
        kernels = air[3] == 3378 && air[2] >= 2790 && nir[2] >= 1609 && isa[2] >= 1609
    }
    /^library exports AIR=/ {
        split($3, lib, /[=\/]/)
        exports = lib[3] == 4445 && lib[2] >= 4429
    }
    END { exit !(kernels && exports) }
' "$out/mps.log"
