#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
cd "$(dirname "$0")/../.."
source native-platform/scripts/native_build.sh
export PYTHONDONTWRITEBYTECODE=1
mode=${1:---offline}
[[ $# -le 1 && ( $mode == --offline || $mode == --live ) ]] || exit 64
root=/tmp/native-media-proto
mkdir -p "$root"
out=$(mktemp -d "$root/gop.XXXXXXXX")
echo "Evidence $out"
python3 native-media/scripts/counters.py "$mode" >"$out/before"
cc=(native_binary "$native_cc" -arch x86_64 -std=c11 -g -Wall -Wextra -Werror)
v=native-media/vdbox
a=native-media/avd_driver
python3 "$v/hevc_frame.py" main10 > "$out/main10.265"
for variant in sanitize thread release; do
    opts=(-O2)
    case "$variant" in
        sanitize) opts=(-O1 -fsanitize=address,undefined -fno-sanitize-recover=all) ;;
        thread) opts=(-O1 -fsanitize=thread) ;;
    esac
    dir="$out/$variant"
    mkdir "$dir"
    native_queue "${cc[@]}" "${opts[@]}" "$v"/{dpb,test_dpb}.c -o "$dir/dpb"
    native_queue "${cc[@]}" "${opts[@]}" "$v"/{dpb,gop,xe_lpm,hevc_hcp,av1_avp}.c \
        -framework VideoToolbox -framework CoreMedia -framework CoreVideo -framework CoreFoundation -o "$dir/gop"
done
native_wait
for variant in sanitize thread release; do
    dir="$out/$variant"
    "$dir/dpb"
    "$dir/gop" < "$out/main10.265" | tee "$dir/result"
done
for tool in overlap large_mi; do
    native_queue "${cc[@]}" -O2 -Imatebook14-native/tools/native-bringup/gva-abi -Iintelxe-mtl/kernel/IntelXe/uapi \
        -framework CoreFoundation -framework IOSurface -framework IOKit \
        "$a/$tool.c" "$a/transport.c" -o "$dir/$tool"
done
native_wait
native-media/scripts/audit_media.sh static "$out/" "$dir"/{gop,dpb,overlap,large_mi}
for tool in dpb gop; do
    leaks --atExit -- "$dir/$tool" < "$out/main10.265" >"$out/$tool.leaks"
    grep '0 leaks for 0 total leaked bytes' "$out/$tool.leaks"
done
if [[ $mode == --live ]]; then
    python3 native-media/scripts/counters.py >"$out/pre-live"
    status=0
    leaks --atExit -- "$dir/overlap" --live | tee "$out/overlap.log" || status=$?
    if (( status == 0 )); then
        "$dir/large_mi" --live | tee "$out/large.log" || status=$?
    fi
    python3 native-media/scripts/counters.py >"$out/after"
    python3 - "$out" <<'PY'
import re, sys
from pathlib import Path
for name in ('dispatch_faults', 'missed_irq', 'hang', 'stall'):
    values = [re.search(r'\b'+name+r'[:=](0x[\da-fA-F]+|\d+(?:/\d+)?)\b',
                        (Path(sys.argv[1])/stage).read_text())[1]
              for stage in ('before', 'pre-live', 'after')]
    if len(set(values)) != 1:
        sys.exit(f'{name} changed {values}')
    print(name, *values, 'delta=0')
PY
    (( status == 0 )) || exit "$status"
    grep -Fx 'triple pending rounds=10' "$out/overlap.log"
    grep '0 leaks for 0 total leaked bytes' "$out/overlap.log"
fi
exec native-media/scripts/verify_stage2k.sh "$mode"
