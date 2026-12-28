#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
umask 077
cd "$(dirname "$0")"
export PATH=/usr/bin:/bin:/usr/sbin
source ../scripts/native_build.sh
[[ $# -le 1 && ( $# == 0 || $1 == --fast ) ]] || exit 64
modes=(0 1)
if [[ ${1:-} == --fast ]]; then modes=(1); fi
work=$(mktemp -d /tmp/flmh-build.XXXXXXXX)
trap 'rm -rf "$work"' EXIT
flags=(-arch x86_64 -std=c++17 -Wall -Wextra -Werror -O2)
sdk=$(xcrun --show-sdk-path)
name=FLMHPlatformNative
resource=$("$native_cc" -print-resource-dir)
for mode in "${modes[@]}"; do
    sim=(native_binary "$native_cxx" -DFLMH_NATIVE_ALLOW_START="$mode" "${flags[@]}" sim.cpp)
    native_queue "${sim[@]}" -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -o "$work/sim-$mode"
    if (( $# == 0 )); then
        native_queue "${sim[@]}" -fsanitize=thread -o "$work/tsan-$mode"
        native_queue "${sim[@]}" -o "$work/plain-$mode"
    fi
    native_queue native_compile "$native_cxx" "${flags[@]}" -mkernel -fapple-kext -fno-exceptions -fno-rtti -DKERNEL -nostdinc \
        -isystem "$sdk/System/Library/Frameworks/Kernel.framework/Headers" \
        -isystem "$resource/include" -DFLMH_NATIVE_ALLOW_START="$mode" \
        -c "$name.cpp" -o "$work/$mode.o"
done
native_wait
for mode in "${modes[@]}"; do
    "$work/sim-$mode"
    if (( $# == 0 )); then
        TSAN_OPTIONS=halt_on_error=1 "$work/tsan-$mode"
        leaks --atExit -- "$work/plain-$mode" >"$work/leaks.log" 2>&1 || { cat "$work/leaks.log"; exit 1; }
        grep '0 leaks for 0 total leaked bytes' "$work/leaks.log"
    fi
    bundle="$work/$mode/$name.kext"
    bin="$bundle/Contents/MacOS/$name"
    mkdir -p "$(dirname "$bin")"
    cp Info.plist "$bundle/Contents/"
    if [[ $mode == 1 ]]; then
        /usr/libexec/PlistBuddy -c 'Add :OSBundleLibraries:com.apple.iokit.IOACPIFamily string 1.4' "$bundle/Contents/Info.plist"
        /usr/libexec/PlistBuddy -c 'Add :OSBundleLibraries:com.apple.kpi.unsupported string 25.6.0' "$bundle/Contents/Info.plist"
    fi
    "$native_cc" -arch x86_64 -nostdlib -Wl,-kext "$work/$mode.o" -o "$bin"
    codesign --force --sign - "$bundle"
    codesign --verify --strict "$bundle"
    python3 -B -Werror verify.py "$bin" "$mode" | tee "$work/$mode.txt"
done
if (( $# == 0 )); then python3 -B -Werror stage.py "$work"; fi
