#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
cd "$(dirname "$0")/.."
source ../native-platform/scripts/native_build.sh
[[ $# -le 1 && ( $# == 0 || $1 == --fast ) ]] || exit 64
starts=(0 1)
variants=(address,undefined thread leaks)
if [[ ${1:-} == --fast ]]; then
    starts=(1)
    variants=(address,undefined)
fi
K=/Library/Developer/KDKs/KDK_26.7.3_25G342.kdk/System/Library
[[ $(plutil -extract ProductBuildVersion raw "$K/CoreServices/SystemVersion.plist") == 25G342 ]]
sdk=$(xcrun --show-sdk-path)
flags=(-arch x86_64 -std=c++17 -Wall -Wextra -Werror -O2)
resource=$(xcrun clang -print-resource-dir)
plutil -lint kext/Info.plist keyboard/Info.plist
for start in "${starts[@]}"; do
    echo "FLMH_INPUT_ALLOW_START=$start FLMH_KBD_ALLOW_START=$start"
    out=build/start-$start
    for device in FLMHTouchpad FLMHKeyboard; do
        files=(core/*.cpp kext/*.cpp)
        src=kext
        if [[ $device == FLMHKeyboard ]]; then
            files=(keyboard/*.cpp)
            src=keyboard
        fi
        bundle=$out/$device.kext/Contents
        bin=$bundle/MacOS/$device
        mkdir -p "$bundle/MacOS"
        cp "$src"/Info.plist "$bundle/"
        if [[ $device == FLMHKeyboard && $start == 1 ]]; then
            plutil -replace IOKitPersonalities -json '{"FLMHSet1Provider":{
                "CFBundleIdentifier":"org.hacktion.FLMHKeyboard","IOClass":"FLMHSet1Provider",
                "IOProviderClass":"IOACPIPlatformDevice","IONameMatch":"PNP0303"}}' "$bundle/Info.plist"
        fi
        objects=()
        for file in "${files[@]}"; do
            obj=$out/$device-$(basename "$file" .cpp).o
            native_queue native_compile "$native_cxx" -mkernel "${flags[@]}" -fapple-kext -fno-exceptions -fno-rtti \
                -Iabi/25G342 -DKERNEL -DFLMH_INPUT_ALLOW_START="$start" -DFLMH_KBD_ALLOW_START="$start" -nostdinc \
                -isystem "$sdk/System/Library/Frameworks/Kernel.framework/Headers" \
                -isystem "$resource/include" -c "$file" -o "$obj"
            objects+=("$obj")
        done
        native_wait
        "$native_cc" -arch x86_64 -nostdlib -Wl,-kext "${objects[@]}" -o "$bin"
    done
done

for start in "${starts[@]}"; do
    for device in FLMHTouchpad FLMHKeyboard; do
        bin=build/start-$start/$device.kext/Contents/MacOS/$device
        native_queue python3 -B abi/25G342/verify.py "$K" "$bin" "$start"
    done
done

for test in keyboard mt2 sim; do
    sources=("tests/$test.cpp")
    if [[ $test != keyboard ]]; then sources+=(core/*.cpp); fi
    sources+=(keyboard/Set1.cpp)
    if [[ $test == mt2 ]]; then sources+=(-framework CoreFoundation -framework IOKit); fi
    for variant in "${variants[@]}"; do
        opts=("${flags[@]}")
        if [[ $variant != leaks ]]; then
            opts+=(-fsanitize="$variant" -fno-sanitize-recover=all -fno-omit-frame-pointer)
        fi
        native_queue native_binary "$native_cxx" "${opts[@]}" "${sources[@]}" -o "build/$test-$variant"
    done
done
native_wait

# Keep HID fixtures and Darwin leaks runs isolated from one another.
for test in keyboard mt2 sim; do
    for variant in "${variants[@]}"; do
        echo "$test $variant"
        bin=build/$test-$variant
        if [[ $variant == leaks ]]; then
            leaks --atExit -- "$bin" >"$bin.log" 2>&1
            grep '0 leaks for 0 total leaked bytes' "$bin.log"
        else
            "$bin"
        fi
    done
done
