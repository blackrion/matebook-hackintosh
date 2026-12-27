#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
cd "$(dirname "$0")/.."
K=/Library/Developer/KDKs/KDK_26.7.3_25G342.kdk
[[ $(sw_vers -buildVersion) == 25G342 && $(uname -m) == x86_64 &&
   $(plutil -extract ProductBuildVersion raw "$K/System/Library/CoreServices/SystemVersion.plist") == 25G342 ]] ||
    { echo "Requires x86_64 Tahoe 25G342 and matching KDK" >&2; exit 1; }
mkdir -p build
sdk=$(xcrun --show-sdk-path)
flags=(-arch x86_64 -Wall -Wextra -Werror -O2)
kernel_flags=( "${flags[@]}" -std=c++17 -mkernel -fapple-kext -fno-exceptions -fno-rtti \
        -DKERNEL -nostdinc -isystem "$sdk/System/Library/Frameworks/Kernel.framework/Headers" \
        -isystem "$(clang -print-resource-dir)/include" -Iabi/25G342)
for mode in 0 1; do
    out=build
    if [[ $mode == 1 ]]; then out=build/isolated; fi
    mkdir -p "$out"
    echo "XE_ALLOW_LIVE_HW_START=$mode"
    for n in XeGraphics XeFramebuffer; do
        for file in "$n"/{core,hw}/*.cpp; do
            xcrun clang++ "${kernel_flags[@]}" -DXE_ALLOW_LIVE_HW_START=$mode -c "$file" -o "$out/$(basename "$file" .cpp).o"
        done
        xcrun clang++ "${kernel_flags[@]}" -DXE_ALLOW_LIVE_HW_START=$mode -S "$n/$n.cpp" -o "$out/$n.s"
    done
    python3 -B abi/25G342/verify.py "$K" "$out"
done
xcrun clang "${flags[@]}" -std=c11 -fsanitize=address,undefined -fno-sanitize-recover=all \
    -c XeMTLDriver/IOAccel.c -o build/test-io.o
for suite in core sync hardware lifecycle connections; do
    xcrun clang++ "${flags[@]}" -std=c++17 -fsanitize=address,undefined -fno-sanitize-recover=all \
        -fno-omit-frame-pointer "tests/$suite.cpp" XeGraphics/{core,hw}/*.cpp XeFramebuffer/{core,hw}/*.cpp build/test-io.o -framework IOKit -o "build/$suite-tests"
    "build/$suite-tests"
done
xcrun clang "${flags[@]}" -std=c11 -fsanitize=address,undefined -fno-sanitize-recover=all \
    tests/ioaccel.c XeMTLDriver/IOAccel.c -framework IOKit -o build/ioaccel-tests
build/ioaccel-tests

# Apple's ASan runtime lacks LeakSanitizer. Check the same fixture with
# the system allocator, without ASan interposition.
xcrun clang++ "${flags[@]}" -std=c++17 tests/connections.cpp XeGraphics/{core,hw}/*.cpp \
    XeFramebuffer/{core,hw}/*.cpp -o build/connections-leaks
leaks --atExit -- build/connections-leaks > build/leaks.log 2>&1 || { cat build/leaks.log; exit 1; }
grep -F '0 leaks for 0 total leaked bytes.' build/leaks.log

(cd ../matebook14-native/tests && python3 -B -m unittest test_references test_asset_hygiene)
source scripts/compiler.sh
xcrun clang "${flags[@]}" -std=c11 "${includes[@]}" -isystem ../intelxe-mtl/kernel/IntelXe/uapi \
    -c XeMTLDriver/XeTransport.c -o build/XeTransport.o
xcrun clang "${flags[@]}" -std=c11 -c XeMTLDriver/IOAccel.c -o build/IOAccel.o
objects+=(build/XeTransport.o build/IOAccel.o)
bundle="$PWD/build/XeMTLDriver.bundle"
bin="$bundle/Contents/MacOS/XeMTLDriver"
mkdir -p "$(dirname "$bin")"
cp XeMTLDriver/Info.plist "$bundle/Contents/"
xcrun clang "${flags[@]}" -fobjc-arc -bundle "${includes[@]}" XeMTLDriver/XeMTLDevice.m "${objects[@]}" "${libs[@]}" -Wl,-dead_strip \
    -framework Metal -framework Foundation -framework IOSurface -framework IOKit -o "$bin"
codesign --force --sign - "$bundle"
codesign -dv "$bundle"
codesign --verify --strict "$bundle"
deps=$(otool -L "$bin")
echo "$deps"
while read -r path rest; do
    case "$path" in
        /usr/lib/libc++.1.dylib|/usr/lib/libz.1.dylib|/usr/lib/libobjc.A.dylib|/usr/lib/libSystem.B.dylib) ;;
        /System/Library/Frameworks/Metal.framework/Versions/A/Metal|\
        /System/Library/Frameworks/Foundation.framework/Versions/C/Foundation|\
        /System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation|\
        /System/Library/Frameworks/IOSurface.framework/Versions/A/IOSurface|\
        /System/Library/Frameworks/IOKit.framework/Versions/A/IOKit) ;;
        *) echo "Unexpected dependency $path" >&2; exit 1 ;;
    esac
done < <(tail -n +2 <<< "$deps")
nm "$bin" > build/bundle.symbols
if grep -Ei ' (_+anv_|_+vk[A-Z]|_+spirv_|_+LLVM[A-Z]|_+nvmtl|_+nmx|_+nvrm)' build/bundle.symbols; then exit 1; fi
for entry in xeEncodeSubmit xeEncodeSegment xeTransaction xeExchange xeHandshake nm_compile_air_to_intel_cs nm_compile_render brw_compile_cs brw_compile_vs brw_compile_fs; do
    grep -Eq " [tT] _${entry}$" build/bundle.symbols
done
symbols=$(nm -g "$bin")
grep -F ' S _OBJC_CLASS_$_XeMTLDevice' <<< "$symbols"
grep -F ' U _OBJC_CLASS_$_MTLIOAccelDevice' <<< "$symbols"
xcrun clang "${flags[@]}" -fobjc-arc abi/25G342/verify_metal.m \
    -framework Foundation -framework Metal -o build/verify_metal
build/verify_metal "$bundle" 25G342
expect_failure() {
    local expected=$1 status=0
    shift
    build/verify_metal "$@" || status=$?
    [[ "$status" == "$expected" ]] || { echo "Expected $expected, got $status" >&2; exit 1; }
}
expect_failure 64
expect_failure 64 "" 25G342
expect_failure 65 "$bundle" 25G341
echo "Invalid arguments and wrong system build rejected"
xcrun clang "${flags[@]}" -fobjc-arc tests/verify_metal_live.m \
    -framework Foundation -framework Metal -framework IOSurface -o build/verify_metal_live
build/verify_metal_live "$bundle" offline

# Only the explicitly requested hardware gate opens the prototype service.
if [[ ${XE_METAL_LIVE:-0} == 1 ]]; then
    xcrun clang "${flags[@]}" "${includes[@]}" tests/handshake.c -framework IOKit -o build/handshake
    cd ..
    out="$PWD/native-kext/build"
    ./hacktion counters | tee "$out/before"
    # Reject an unexpected sticky fault mask before opening the device.
    python3 -B native-metal/tests/check_counters.py "$out/before" "$out/before" >/dev/null
    "$out/handshake" "$bin"
    cross_process() (
        cd native-kext
        local service="org.hacktion.xe.$(uuidgen)" consumer producer=0
        build/verify_metal_live consume "$1" "$service" &
        consumer=$!
        build/verify_metal_live "$bundle" "$1" "$service" || producer=$?
        wait "$consumer" && [[ $producer == 0 ]]
    )
    for stage in compute render tile4 ipc-render ipc-tile4; do
        status=0
        if [[ $stage == ipc-* ]]; then
            cross_process "${stage#ipc-}" || status=$?
        else
            (cd native-kext && build/verify_metal_live "$bundle" "$stage") || status=$?
        fi
        ./hacktion counters | tee "$out/after-$stage"
        python3 -B native-metal/tests/check_counters.py "$out/before" "$out/after-$stage"
        [[ $status == 0 ]] || exit "$status"
    done
fi
