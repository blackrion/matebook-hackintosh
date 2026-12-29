#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
if (( $# )) && [[ $# != 1 || $1 != --offline ]]; then
    echo "Usage: $0 [--offline]" >&2
    exit 2
fi
NM_VALIDATE=1
source "$(dirname "$0")/stage1_common.sh"
dir=$(mktemp -d "$out/fc-array.XXXXXX")
trap 'rm -rf "$dir"' EXIT
compile_objects "$dir" native-metal/compiler/{air_render,air_to_intel,isa_cache}.c
stage_build "${flags[@]}" "${includes[@]}" native-metal/tests/test_fc_corpus.c \
    "${objs[@]}" "${libs[@]}" -o "$dir/fc_corpus"
audit_stage1 "$dir/fc_corpus" fc-corpus-
"$dir/fc_corpus" /System/Library/PrivateFrameworks/SkyLight.framework/Resources/SkyLightShaders.air64.metallib \
    /System/Library/Frameworks/{CoreImage,QuartzCore}.framework/Resources/default.metallib \
    /System/Library/Frameworks/MetalPerformanceShaders.framework/Frameworks/*.framework/Resources/default.metallib
