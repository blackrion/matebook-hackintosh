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
for n in XeGraphics XeFramebuffer; do
    xcrun clang++ "${flags[@]}" -std=c++17 -mkernel -fapple-kext -fno-exceptions -fno-rtti \
        -DKERNEL -nostdinc -isystem "$sdk/System/Library/Frameworks/Kernel.framework/Headers" \
        -isystem "$(clang -print-resource-dir)/include" -Iabi/25G342 -S "$n/$n.cpp" -o "build/$n.s"
done
python3 -B abi/25G342/verify.py "$K"

bundle="$PWD/build/XeMTLDriver.bundle"
bin="$bundle/Contents/MacOS/XeMTLDriver"
mkdir -p "$(dirname "$bin")"
cp XeMTLDriver/Info.plist "$bundle/Contents/"
xcrun clang "${flags[@]}" -fobjc-arc -bundle XeMTLDriver/XeMTLDevice.m \
    -framework Metal -framework Foundation -framework IOKit -o "$bin"
codesign --force --sign - "$bundle"
codesign -dv "$bundle"
codesign --verify --strict "$bundle"
deps=$(otool -L "$bin")
echo "$deps"
if grep -Eiq 'vulkan|llvm|nvmtl|spir-v|nmx|nvrm' <<< "$deps"; then exit 1; fi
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
