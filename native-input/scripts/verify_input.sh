#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
cd "$(dirname "$0")/.."
K=/Library/Developer/KDKs/KDK_26.7.3_25G342.kdk/System/Library
[[ $(plutil -extract ProductBuildVersion raw "$K/CoreServices/SystemVersion.plist") == 25G342 ]]
sdk=$(xcrun --show-sdk-path)
flags=(-arch x86_64 -std=c++17 -Wall -Wextra -Werror -O2)
resource=$(xcrun clang -print-resource-dir)
plutil -lint kext/Info.plist
for start in 0 1; do
    echo "FLMH_INPUT_ALLOW_START=$start"
    out=build/start-$start
    bundle=$out/FLMHTouchpad.kext/Contents
    bin=$bundle/MacOS/FLMHTouchpad
    mkdir -p "$bundle/MacOS"
    cp kext/Info.plist "$bundle/"
    objects=()
    for file in core/*.cpp kext/*.cpp; do
        obj=$out/$(basename "$file" .cpp).o
        xcrun clang++ -mkernel "${flags[@]}" -fapple-kext -fno-exceptions -fno-rtti \
            -Iabi/25G342 -DKERNEL -DFLMH_INPUT_ALLOW_START="$start" -nostdinc \
            -isystem "$sdk/System/Library/Frameworks/Kernel.framework/Headers" \
            -isystem "$resource/include" -c "$file" -o "$obj"
        objects+=("$obj")
    done
    xcrun clang -arch x86_64 -nostdlib -Wl,-kext "${objects[@]}" -o "$bin"
    python3 -B abi/25G342/verify.py "$K" "$bin" "$start"
done
xcrun clang++ "${flags[@]}" -fsanitize=address,undefined -fno-sanitize-recover=all \
    -fno-omit-frame-pointer tests/sim.cpp core/*.cpp -o build/sim
build/sim
xcrun clang++ "${flags[@]}" -fsanitize=address,undefined -fno-sanitize-recover=all \
    -fno-omit-frame-pointer tests/mt2.cpp core/*.cpp -o build/mt2
build/mt2

# Darwin leaks inspects the normal allocator in a separate, unsanitized process.
xcrun clang++ "${flags[@]}" tests/sim.cpp core/*.cpp -o build/sim-leaks
leaks --atExit -- build/sim-leaks >build/leaks.log 2>&1
grep '0 leaks for 0 total leaked bytes' build/leaks.log
xcrun clang++ "${flags[@]}" tests/mt2.cpp core/*.cpp -o build/mt2-leaks
leaks --atExit -- build/mt2-leaks >build/mt2-leaks.log 2>&1
grep '0 leaks for 0 total leaked bytes' build/mt2-leaks.log
