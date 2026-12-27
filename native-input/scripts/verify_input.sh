#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
cd "$(dirname "$0")/.."
K=/Library/Developer/KDKs/KDK_26.7.3_25G342.kdk/System/Library
[[ $(plutil -extract ProductBuildVersion raw "$K/CoreServices/SystemVersion.plist") == 25G342 ]]
sdk=$(xcrun --show-sdk-path)
flags=(-arch x86_64 -std=c++17 -Wall -Wextra -Werror -O2)
bundle=build/FLMHTouchpad.kext/Contents
bin=$bundle/MacOS/FLMHTouchpad
mkdir -p "$bundle/MacOS"
plutil -lint kext/Info.plist
cp kext/Info.plist "$bundle/"
objects=()
for file in core/*.cpp kext/*.cpp; do
    obj=build/$(basename "$file" .cpp).o
    xcrun clang++ "${flags[@]}" -mkernel -fapple-kext -fno-exceptions -fno-rtti \
        -Iabi/25G342 -DKERNEL -DFLMH_INPUT_ALLOW_START=0 -nostdinc \
        -isystem "$sdk/System/Library/Frameworks/Kernel.framework/Headers" \
        -isystem "$(xcrun clang -print-resource-dir)/include" -c "$file" -o "$obj"
    objects+=("$obj")
done
xcrun clang -arch x86_64 -nostdlib -Wl,-kext "${objects[@]}" -o "$bin"
python3 -B abi/25G342/verify.py "$K" "$bin"
xcrun clang++ "${flags[@]}" -fsanitize=address,undefined -fno-sanitize-recover=all \
    -fno-omit-frame-pointer tests/sim.cpp core/*.cpp -o build/sim
build/sim
