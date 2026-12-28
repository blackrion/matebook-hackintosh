#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
umask 077
cd "$(dirname "$0")"
export PATH=/usr/bin:/bin:/usr/sbin
work=$(mktemp -d /tmp/flmh-build.XXXXXXXX)
trap 'rm -rf "$work"' EXIT
flags=(-arch x86_64 -std=c++17 -Wall -Wextra -Werror -O2)
sdk=$(xcrun --show-sdk-path)
for mode in 0 1; do
    clang++ -DFLMH_NATIVE_ALLOW_START="$mode" "${flags[@]}" -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer sim.cpp -o "$work/sim"
    "$work/sim"
    clang++ -DFLMH_NATIVE_ALLOW_START="$mode" "${flags[@]}" -fsanitize=thread sim.cpp -o "$work/tsan"
    TSAN_OPTIONS=halt_on_error=1 "$work/tsan"
    clang++ -DFLMH_NATIVE_ALLOW_START="$mode" "${flags[@]}" sim.cpp -o "$work/plain"
    leaks --atExit -- "$work/plain" >"$work/leaks.log" 2>&1 || { cat "$work/leaks.log"; exit 1; }
    grep '0 leaks for 0 total leaked bytes' "$work/leaks.log"
    name=FLMHPlatformNative
    bundle="$work/$mode/$name.kext"
    bin="$bundle/Contents/MacOS/$name"
    mkdir -p "$(dirname "$bin")"
    cp Info.plist "$bundle/Contents/"
    if [[ $mode == 1 ]]; then
        /usr/libexec/PlistBuddy -c 'Add :OSBundleLibraries:com.apple.iokit.IOACPIFamily string 1.4' "$bundle/Contents/Info.plist"
        /usr/libexec/PlistBuddy -c 'Add :OSBundleLibraries:com.apple.kpi.unsupported string 25.6.0' "$bundle/Contents/Info.plist"
    fi
    clang++ "${flags[@]}" -mkernel -fapple-kext -fno-exceptions -fno-rtti -DKERNEL -nostdinc \
        -isystem "$sdk/System/Library/Frameworks/Kernel.framework/Headers" \
        -isystem "$(clang -print-resource-dir)/include" -DFLMH_NATIVE_ALLOW_START="$mode" \
        -c "$name.cpp" -o "$work/$mode.o"
    clang -arch x86_64 -nostdlib -Wl,-kext "$work/$mode.o" -o "$bin"
    codesign --force --sign - "$bundle"
    codesign --verify --strict "$bundle"
    python3 -B -Werror verify.py "$bin" "$mode" | tee "$work/$mode.txt"
done
python3 -B -Werror stage.py "$work"
