#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
cd "$(dirname "$0")/../.."
source native-platform/scripts/native_build.sh
modes=(sanitize thread release)
(( $# <= 1 )) || exit 64
case ${1:-} in
    --fast) modes=(sanitize); set -- --offline ;;
    --offline|"") ;;
    *) exit 64 ;;
esac
root=/tmp/native-media-proto
mkdir -p "$root"
out=$(mktemp -d "$root/avd.XXXXXXXX")
echo "Evidence $out"
python3 -B native-media/scripts/counters.py "${1:---live}" | tee "$out/before"
src=native-media/avd_driver
pack=(native-media/vdbox/{encode_pak,hevc_hcp,xe_lpm,av1_avp,vebox}.c)
cc=(native_binary "$native_cc" -arch x86_64 -std=c11 -Wall -Wextra -Werror -g
    -Imatebook14-native/tools/native-bringup/gva-abi -Iintelxe-mtl/kernel/IntelXe/uapi
    -framework CoreFoundation -framework IOSurface -framework IOKit)
printf '%s\n' _AVD_CreateAVDAccelerator _AVD_DestroyAVDAccelerator > "$out/exports"
for mode in "${modes[@]}"; do
    echo "AVD build and test $mode"
    dir=$out/$mode
    bundle=$dir/XeVADriver.bundle
    bin=$bundle/Contents/MacOS/XeVADriver
    mkdir -p "$bundle/Contents/MacOS"
    opts=(-O2)
    if [[ $mode == sanitize ]]; then opts=(-O1 -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer); fi
    if [[ $mode == thread ]]; then opts=(-O1 -fsanitize=thread -fno-omit-frame-pointer); fi
    replay=$dir/replay
    factory=(native_binary "$native_cc" -arch x86_64 -std=c11 -Wall -Wextra -Werror -g
             -Imatebook14-native/tools/native-bringup/gva-abi "${opts[@]}")
    native_queue "${factory[@]}" -bundle -Wl,-exported_symbols_list,"$out/exports" "$src/factory.c" "$src/presentation.c" -o "$bin"
    native_queue "${factory[@]}" "$src/test_factory.c" "$src/test_presentation.c" -framework IOKit -o "$dir/factory"
    native_queue "${cc[@]}" "${opts[@]}" -bundle -Wl,-exported_symbols_list,"$out/exports" \
        "$src/driver.c" "$src/transport.c" "${pack[@]}" -o "$replay"
    native_queue "${cc[@]}" "${opts[@]}" "$src/test_avd_host.c" "${pack[@]}" -o "$dir/host"
    native_wait
    codesign -s - "$replay"
    codesign --verify --strict "$replay"
    cp "$src/Info.plist" "$bundle/Contents/Info.plist"
    python3 -B native-media/abi/25G342/discovery.py "$bundle"
    plutil -lint "$bundle/Contents/Info.plist"
    if [[ -d $bin.dSYM ]]; then mv "$bin.dSYM" "$dir/"; fi
    codesign -s - "$bundle"
    codesign --verify --strict "$bundle"
    nm -gjU "$bin" | LC_ALL=C sort > "$dir/exports"
    diff -u "$out/exports" "$dir/exports"
    nm -gjU "$replay" | LC_ALL=C sort | diff -u "$out/exports" -
    native-media/scripts/audit_media.sh static "$dir/replay." "$replay"
    native-media/scripts/audit_media.sh static "$dir/" "$bin"
    if [[ $mode == release ]]; then
        if tail -n +2 "$dir/deps" | grep -Ev '^[[:space:]]+/usr/lib/libSystem.B.dylib '; then exit 1; fi
        if tail -n +2 "$dir/replay.deps" | grep -Ev '^[[:space:]]+(/usr/lib/libSystem.B.dylib|/System/Library/Frameworks/(CoreFoundation|IOSurface|IOKit)\.framework/)'; then exit 1; fi
    fi
    "$dir/factory" "$bin" | tee "$dir/discovery"
    "$dir/host" "$replay" | tee "$dir/offline"
done
if [[ $mode == sanitize ]]; then exit 0; fi
leaks --atExit -- "$dir/factory" "$bin" > "$out/factory.leaks"
grep '0 leaks for 0 total leaked bytes' "$out/factory.leaks"
leaks --atExit -- "$dir/host" "$replay" > "$out/leaks"
grep '0 leaks for 0 total leaked bytes' "$out/leaks"
if [[ ${1:-} == --offline ]]; then exit 0; fi
python3 -B native-media/scripts/counters.py > "$out/pre-live"
status=0
leaks --atExit -- "$dir/host" "$replay" --live | tee "$out/live" || status=$?
python3 -B native-media/scripts/counters.py | tee "$out/after"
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
python3 - "$out/live" <<'CHECK'
import re, sys
from pathlib import Path
rows = re.findall(r"GT1 concurrent (VCS0|VCS1|VECS0) (NV12|P010) round=(\d+) (\d+/\d+) store=(\w+) post=(\w+) fence=(\w+)", Path(sys.argv[1]).read_text())
if len(rows) != 30 or any(len({r[i] for r in rows}) != 30 for i in (4, 5, 6)):
    sys.exit("Missing or duplicate live signatures")
for name in ("VCS0", "VCS1", "VECS0"):
    matches = [r for r in rows if r[0] == name]
    if sorted(int(r[2]) for r in matches) != list(range(1, 11)):
        sys.exit("Missing rounds for " + name)
    for fmt, size in (("NV12", "8192/8192"), ("P010", "12288/12288")):
        if sum(r[1] == fmt and r[3] == size for r in matches) != 5:
            sys.exit("Unexpected allocation coverage for " + name)
    print(name, "5 NV12 + 5 P010 PASS")
CHECK
test "$(grep -c "0 leaks for 0 total leaked bytes" "$out/live")" = 5
for engine in VCS0 VCS1; do
    for format in NV12 P010; do
        grep -E "^handoff $engine -> VECS0 $format id=[1-9][0-9]* [0-9]+ bytes PASS$" "$out/live"
    done
done
test "$(grep -c "GT1 VCS0 Schedule" "$out/live")" = 10
test "$(grep -c "GT1 VECS0 Schedule" "$out/live")" = 10
for format in NV12 P010; do
    for route in ENC PAK HEVC; do
        test "$(grep -c "GT1 VCS0 $route $format input unchanged" "$out/live")" = 5
    done
done
grep -Fx "live round 10/10 released" "$out/live"
exit "$status"
