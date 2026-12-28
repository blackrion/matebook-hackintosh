#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
cd "$(dirname "$0")/../.."
source native-platform/scripts/native_build.sh
mode=${1:---offline}
[[ $# -le 1 && ( $mode == --offline || $mode == --bind ) ]] || exit 64
export PYTHONDONTWRITEBYTECODE=1
mkdir -p /tmp/native-media-proto
out=$(mktemp -d /tmp/native-media-proto/c2.XXXXXXXX)
echo "Evidence $out"
python3 native-media/scripts/counters.py "$mode" >"$out/before"
cc=(native_binary "$native_cc" -arch x86_64 -std=c11 -g -Wall -Wextra -Werror)
v=native-media/vdbox
a=native-media/avd_driver
native_queue "${cc[@]}" "$v"/{test_c1,xe_lpm}.c -o "$out/c1"
native_queue "${cc[@]}" "$v/frame.c" -o "$out/frame"
native_wait
"$out/c1" >"$out/c1.bin"
"$out/frame" >"$out/frame.264"
shasum -a 256 -c - <<HASH
b1516d4d6cf40472a6f093e43827e6b15559b8babfd264705bb8be1e955757d0  $out/c1.bin
f8313abffdd16763e2d58b232055951099926047cd5a16d76b40c38ee1d18e75  $out/frame.264
HASH
cc+=(-DXE_C2_BIND_ONLY -Imatebook14-native/tools/native-bringup/gva-abi -Iintelxe-mtl/kernel/IntelXe/uapi
    -framework CoreFoundation -framework IOKit "$a"/{c2,transport}.c)
args=("$out/c1.bin" "$out/frame.264")
native_queue "${cc[@]}" -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -o "$out/sanitize"
native_queue "${cc[@]}" -O2 -o "$out/check"
native_wait
"$out/sanitize" --offline "${args[@]}"
leaks --atExit -- "$out/check" --offline "${args[@]}" >"$out/leaks"
grep '0 leaks for 0 total leaked bytes' "$out/leaks"
if [[ $mode == --bind ]]; then
    python3 native-media/scripts/counters.py >"$out/pre"
    status=0
    "$out/check" --bind "${args[@]}" | tee "$out/bind" || status=$?
    python3 native-media/scripts/counters.py >"$out/post"
    python3 - "$out" <<'PY'
from pathlib import Path
import re, sys
for name in ('stall', 'hang', 'missed_irq', 'dispatch_faults'):
    pair = [re.search(r'\b'+name+r'[:=](0x[\da-fA-F]+|\d+(?:/\d+)?)\b',
                      (Path(sys.argv[1])/stage).read_text())[1] for stage in ('pre','post')]
    if pair[0] != pair[1]:
        sys.exit(f'{name} changed {pair}')
    print(name, *pair, 'delta=0')
PY
    exit "$status"
fi
