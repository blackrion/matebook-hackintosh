#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
NM_VALIDATE=1
source "$(dirname "$0")/stage1_common.sh"
dir=$(mktemp -d "$out/isa-test.XXXXXX")
trap 'rm -rf "$dir"' EXIT
clang "${flags[@]}" "${includes[@]}" native-metal/compiler/{air_render,air_to_intel,isa_cache}.c \
    native-metal/tests/test_isa_cache.c "${objs[@]}" "${libs[@]}" -o "$out/test_isa_cache"
audit_stage1 "$out/test_isa_cache" isa-cache-
"$out/test_isa_cache" "$dir" /System/Library/Frameworks/CoreImage.framework/Resources/default.metallib
