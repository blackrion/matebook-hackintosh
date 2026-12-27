#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
NM_VALIDATE=1
source "$(dirname "$0")/stage1_common.sh"
dir=$(mktemp -d "$out/archive.XXXXXX")
trap 'rm -rf "$dir"' EXIT
archive=native-metal/compiler/binary_archive.c
live=native-metal/xe_submit/archive_live.c
frameworks=(-framework IOKit -framework IOSurface -framework CoreFoundation)
clang "${flags[@]}" -fsanitize=address,undefined -fno-sanitize-recover=all \
    "$archive" native-metal/tests/test_binary_archive.c -o "$dir/check"
"$dir/check" "$dir/test"
clang "${flags[@]}" "$archive" native-metal/tests/test_binary_archive.c -o "$dir/leak-check"
leaks --atExit -- "$dir/leak-check" "$dir/test"
for name in vec_add tri_render func_const; do
    xcrun -sdk macosx metal -Wall -Wextra -Werror -c "native-metal/tests/$name.metal" -o "$dir/$name.air"
done
xcrun -sdk macosx metallib "$dir"/*.air -o "$dir/test.metallib"
clang "${flags[@]}" "${includes[@]}" "$archive" "$live" "${frameworks[@]}" -o "$dir/load"
nm "$dir/load" > "$dir/load-symbols.txt"
if grep -E ' _(nm_compile_|nm_air_bc_|brw_|nir_)' "$dir/load-symbols.txt"; then
    echo "Unexpected compiler in archive loader" >&2
    exit 1
fi
for src in air_render air_to_intel; do
    clang "${flags[@]}" "${includes[@]}" -c "native-metal/compiler/$src.c" -o "$dir/$src.o"
    objs+=("$dir/$src.o")
done
clang "${flags[@]}" "${includes[@]}" -DNM_ARCHIVE_BUILD "$archive" "$live" \
    "${objs[@]}" "${libs[@]}" "${frameworks[@]}" -o "$dir/create"
audit_stage1 "$dir/create" archive-create-
"$dir/create" "$dir/pipelines" "$dir/test.metallib"
"$dir/create" "$dir/repeat" "$dir/test.metallib" > "$dir/repeat.log"
cmp "$dir/pipelines" "$dir/repeat"
echo "Two cold processes produced byte-identical archives"
run_stage1 "$dir/load" "$dir/test.metallib" archive-load- "$dir/pipelines"
clang "${flags[@]}" "${includes[@]}" native-metal/compiler/isa_cache.c \
    native-metal/xe_submit/coreimage_live.c "${objs[@]}" "${libs[@]}" "${frameworks[@]}" -o "$dir/chain"
unset NM_CI_OFFLINE
run_stage1 "$dir/chain" /System/Library/Frameworks/CoreImage.framework/Resources/default.metallib \
    ci-chain- chain "$dir"
