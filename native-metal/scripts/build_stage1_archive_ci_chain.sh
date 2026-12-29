#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
NM_VALIDATE=1
source "$(dirname "$0")/stage1_common.sh"
dir=$(mktemp -d "$out/archive.XXXXXX")
trap 'rm -rf "$dir"' EXIT
archive=native-metal/compiler/binary_archive.c
stage_build "${flags[@]}" -fsanitize=address,undefined -fno-sanitize-recover=all \
    "$archive" native-metal/tests/test_binary_archive.c -o "$dir/check"
"$dir/check" "$dir/test"
stage_build "${flags[@]}" "$archive" native-metal/tests/test_binary_archive.c -o "$dir/leak-check"
leaks --atExit -- "$dir/leak-check" "$dir/test"
