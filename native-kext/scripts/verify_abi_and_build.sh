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
for n in XeGraphics XeFramebuffer; do
    for file in "$n"/{core,hw}/*.cpp; do
        xcrun clang++ "${kernel_flags[@]}" -c "$file" -o "build/$(basename "$file" .cpp).o"
    done
    xcrun clang++ "${kernel_flags[@]}" -S "$n/$n.cpp" -o "build/$n.s"
done
for suite in core sync hardware; do
    xcrun clang++ "${flags[@]}" -std=c++17 -fsanitize=address,undefined -fno-sanitize-recover=all \
        -fno-omit-frame-pointer "tests/$suite.cpp" XeGraphics/{core,hw}/*.cpp XeFramebuffer/{core,hw}/*.cpp -o "build/$suite-tests"
    "build/$suite-tests"
done
xcrun clang "${flags[@]}" -std=c11 -fsanitize=address,undefined -fno-sanitize-recover=all \
    tests/ioaccel.c XeMTLDriver/IOAccel.c -framework IOKit -o build/ioaccel-tests
build/ioaccel-tests
python3 -B abi/25G342/verify.py "$K"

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
for entry in xeTransaction xeExchange xeHandshake nm_compile_air_to_intel_cs nm_compile_render brw_compile_cs brw_compile_vs brw_compile_fs; do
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
    for stage in compute render tile4; do
        status=0
        (cd native-kext && build/verify_metal_live "$bundle" "$stage") || status=$?
        ./hacktion counters | tee "$out/after-$stage"
        python3 -B native-metal/tests/check_counters.py "$out/before" "$out/after-$stage"
        [[ $status == 0 ]] || exit "$status"
    done
fi
