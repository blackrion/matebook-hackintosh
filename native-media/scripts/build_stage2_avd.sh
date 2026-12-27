#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
cd "$(dirname "$0")/../.."
if (( $# > 1 )) || [[ ${1:-} != "" && $1 != --offline ]]; then exit 64; fi
root=/tmp/native-media-proto
mkdir -p "$root"
out=$(mktemp -d "$root/avd.XXXXXXXX")
echo "Evidence $out"
./hacktion counters | tee "$out/before"
src=native-media/avd_driver
pack=(native-media/vdbox/{encode_pak,hevc_hcp,xe_lpm,av1_avp,vebox}.c)
cc=(clang -arch x86_64 -std=c11 -Wall -Wextra -Werror -g
    -Imatebook14-native/tools/native-bringup/gva-abi -Iintelxe-mtl/kernel/IntelXe/uapi
    -framework CoreFoundation -framework IOSurface -framework IOKit)
printf '%s\n' _AVD_CreateAVDAccelerator _AVD_DestroyAVDAccelerator > "$out/exports"
for mode in sanitize release; do
    dir=$out/$mode
    bundle=$dir/XeVADriver.bundle
    bin=$bundle/Contents/MacOS/XeVADriver
    mkdir -p "$bundle/Contents/MacOS"
    opts=(-O2)
    if [[ $mode == sanitize ]]; then opts=(-O1 -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer); fi
    "${cc[@]}" "${opts[@]}" -bundle -Wl,-exported_symbols_list,"$out/exports" \
        "$src/driver.c" "$src/transport.c" "${pack[@]}" -o "$bin"
    "${cc[@]}" "${opts[@]}" "$src/test_avd_host.c" "${pack[@]}" -o "$dir/host"
    cat > "$bundle/Contents/Info.plist" <<'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<plist version="1.0"><dict>
<key>CFBundleIdentifier</key><string>org.hacktion.XeVADriver</string>
<key>CFBundleExecutable</key><string>XeVADriver</string>
<key>CFBundlePackageType</key><string>BNDL</string>
<key>CFBundleVersion</key><string>1</string>
<key>CFBundleShortVersionString</key><string>0.1</string>
</dict></plist>
PLIST
    plutil -lint "$bundle/Contents/Info.plist"
    if [[ -d $bin.dSYM ]]; then mv "$bin.dSYM" "$dir/"; fi
    codesign -s - "$bundle"
    codesign --verify --strict "$bundle"
    nm -gjU "$bin" | LC_ALL=C sort > "$dir/exports"
    diff -u "$out/exports" "$dir/exports"
    if [[ $mode == release ]]; then
        otool -L "$bin" | tee "$dir/deps"
        nm -u "$bin" > "$dir/imports"
        if tail -n +2 "$dir/deps" | grep -Ev '^[[:space:]]+(/usr/lib/libSystem.B.dylib|/System/Library/Frameworks/(CoreFoundation|IOSurface|IOKit)\.framework/)'; then exit 1; fi
        if grep -Ei 'libav(codec|util)|ffmpeg|vulkan|libanv|Metal|_MTL|LLVM|GPUCompiler' "$dir/imports"; then exit 1; fi
    fi
    "$dir/host" "$bin" | tee "$dir/offline"
done
leaks --atExit -- "$dir/host" "$bin" > "$out/leaks"
grep '0 leaks for 0 total leaked bytes' "$out/leaks"
if [[ ${1:-} == --offline ]]; then exit 0; fi
./hacktion counters > "$out/pre-live"
status=0
leaks --atExit -- "$dir/host" "$bin" --live | tee "$out/live" || status=$?
./hacktion counters | tee "$out/after"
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
grep -q "0 leaks for 0 total leaked bytes" "$out/live"
test "$(grep -c "GT1 VCS0 Schedule" "$out/live")" = 10
test "$(grep -c "GT1 VECS0 Schedule" "$out/live")" = 10
for format in NV12 P010; do
    for route in ENC PAK HEVC; do
        test "$(grep -c "GT1 VCS0 $route $format input unchanged" "$out/live")" = 5
    done
done
grep -Fx "live round 10/10 released" "$out/live"
exit "$status"
