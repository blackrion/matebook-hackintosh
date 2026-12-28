#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
cd "$(dirname "$0")/.."
dir=$(mktemp -d /tmp/nm-dump-test.XXXXXX)
trap 'rm -rf "$dir"' EXIT
dump=scripts/dump_3layer.sh
for shader in vec_add tri_render; do
    NM_DUMP_LEAKS=1 "$dump" "tests/$shader.metal" > "$dir/$shader"
    count=1
    if [[ $shader == tri_render ]]; then count=2; fi
    [[ $(grep -c '^define ' "$dir/$shader") -ge $count ]]
    [[ $(grep -c '^impl main {' "$dir/$shader") == $((2*count)) ]]
    [[ $(grep -c '^0x00000000:' "$dir/$shader") == $count ]]
    grep -q "^=== Layer 3 BRW" "$dir/$shader"
    grep -q 'send.*EOT' "$dir/$shader"
done
grep -q 'MESA_SHADER_VERTEX' "$dir/tri_render"
grep -q 'MESA_SHADER_FRAGMENT' "$dir/tri_render"
grep -q 'MESA_SHADER_COMPUTE' "$dir/vec_add"
xcrun -sdk macosx metal -c tests/vec_add.metal -o "$dir/test.air"
xcrun -sdk macosx metallib "$dir/test.air" -o "$dir/test.metallib"
"$dump" --entry vec_add "$dir/test.air" "$dir/test.metallib" > "$dir/same"
[[ ! -s $dir/same ]]
sed 's/a\[gid\] + b\[gid\]/a[gid] * b[gid]/' tests/vec_add.metal > "$dir/change.metal"
"$dump" "$dir/test.air" "$dir/change.metal" > "$dir/diff"
grep -q '^+.*fmul' "$dir/diff"
grep -q '^+0x.*mul ' "$dir/diff"
echo "AIR, NIR, EU and unified diff passed"
