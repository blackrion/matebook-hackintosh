#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
NM_VALIDATE=1
source "$(dirname "$0")/stage1_common.sh"
"${cc[@]}" "${flags[@]}" "${includes[@]}" -c native-metal/compiler/air_render.c -o "$out/air_render.o"
objs+=("$out/air_render.o")
stage_build "${flags[@]}" "${includes[@]}" native-metal/tests/test_skylight_corpus.c "${objs[@]}" "${libs[@]}" -o "$out/corpus"
audit_stage1 "$out/corpus" corpus-
"$out/corpus" /System/Library/PrivateFrameworks/SkyLight.framework/Resources/SkyLightShaders.air64.metallib | tee "$out/corpus.log"
xcrun -sdk macosx metal -c native-metal/tests/air_math.metal -o "$out/math.air"
xcrun -sdk macosx metallib "$out/math.air" -o "$out/math.metallib"
"$out/corpus" "$out/math.metallib" --fixture
