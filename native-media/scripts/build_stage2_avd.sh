#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
cd "$(dirname "$0")/../.."
source native-platform/scripts/native_build.sh
modes=(sanitize thread release)
(( $# <= 1 )) || exit 64
case ${1:-} in
    --fast) modes=(sanitize) ;;
    --offline|"") ;;
    *) exit 64 ;;
esac
root=/tmp/native-media-proto
mkdir -p "$root"
out=$(mktemp -d "$root/avd.XXXXXXXX")
echo "Evidence $out"
src=native-media/avd_driver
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
    factory=(native_binary "$native_cc" -arch x86_64 -std=c11 -Wall -Wextra -Werror -g
             -Imatebook14-native/tools/native-bringup/gva-abi "${opts[@]}")
    native_queue "${factory[@]}" -bundle -Wl,-exported_symbols_list,"$out/exports" "$src/factory.c" "$src/presentation.c" -o "$bin"
    native_queue "${factory[@]}" "$src/test_factory.c" "$src/test_presentation.c" -o "$dir/factory"
    native_wait
    cp "$src/Info.plist" "$bundle/Contents/Info.plist"
    python3 -B native-media/abi/25G342/discovery.py "$bundle"
    plutil -lint "$bundle/Contents/Info.plist"
    if [[ -d $bin.dSYM ]]; then mv "$bin.dSYM" "$dir/"; fi
    codesign -s - "$bundle"
    codesign --verify --strict "$bundle"
    nm -gjU "$bin" | LC_ALL=C sort > "$dir/exports"
    diff -u "$out/exports" "$dir/exports"
    native-media/scripts/audit_media.sh static "$dir/" "$bin"
    if [[ $mode == release ]]; then
        if tail -n +2 "$dir/deps" | grep -Ev '^[[:space:]]+/usr/lib/libSystem.B.dylib '; then exit 1; fi
    fi
    "$dir/factory" "$bin" | tee "$dir/discovery"
done
if [[ $mode == sanitize ]]; then exit 0; fi
leaks --atExit -- "$dir/factory" "$bin" > "$out/factory.leaks"
grep '0 leaks for 0 total leaked bytes' "$out/factory.leaks"
