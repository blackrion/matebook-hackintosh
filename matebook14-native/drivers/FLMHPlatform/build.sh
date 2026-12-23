#!/bin/bash
# Set LILU, MKSDK and VSMC_SDK for full link.
# Same toolchain as NMTrust: Command Line Tools clang + acidanthera MacKernelSDK + the Lilu SDK; no Xcode needed.
set -euo pipefail
cd "$(dirname "$0")"
OUT=${OUT_DIR:?set OUT_DIR under /tmp/matebook14-native-* or /tmp/flmh-native-out}
OUT=$(python3 -B -c "import os,sys; print(os.path.realpath(sys.argv[1]))" "$OUT")
case "$OUT" in /private/tmp/flmh-hid-kbd-out|/tmp/flmh-hid-kbd-out|/private/tmp/flmh-native-out|/tmp/flmh-native-out|/tmp/matebook14-native-*|/private/tmp/matebook14-native-*|/private/tmp/matebook14-ab-build|/tmp/matebook14-ab-build) ;; *) exit 2;; esac
mkdir -p "$OUT"
if [[ -n "$(find "$OUT" -type l -print -quit)" ]]; then exit 2; fi
clang++ -I. -Wall -Werror -std=c++17 tests/test_flmh_platform.cpp -o "$OUT/test"
"$OUT/test"
if [[ -z "${LILU:-}${MKSDK:-}${VSMC_SDK:-}" ]]; then echo 'Host core only (no SDK set)'; exit 0; fi
 VSMC_SDK=${VSMC_SDK:-}; SDK="$LILU/Contents/Resources"; if [[ -d "$LILU/Headers" ]]; then SDK="$LILU"; fi; K="$MKSDK/Headers"
[ -f "$SDK/Headers/plugin_start.hpp" ] || { echo "STOP: no Lilu SDK in $LILU (use the DEBUG Lilu.kext)" >&2; exit 1; }
[ -d "$K" ] || { echo "STOP: no MacKernelSDK at $MKSDK" >&2; exit 1; }
if [ -z "$VSMC_SDK" ]; then VSMC_SDK="$(dirname "$LILU")/../vsmc"; fi
[ -f "$VSMC_SDK/VirtualSMCSDK/kern_vsmcapi.hpp" ] || { echo "STOP: no VirtualSMC SDK at $VSMC_SDK" >&2; exit 1; }
mkdir -p "$OUT/FLMHPlatform.kext/Contents/MacOS"; : > "$OUT/build.err"
FLAGS=(-arch x86_64 -mmacosx-version-min=15.0 -fapple-kext -mkernel -mno-sse -mno-sse2 -nostdinc -I"$K" -isystem "$SDK" -isystem "$VSMC_SDK" -I.
       -DKERNEL -DKERNEL_PRIVATE -DDRIVER_PRIVATE -DAPPLE -DNeXT -DPRODUCT_NAME=FLMHPlatform -DMODULE_VERSION=1.0.0
       -std=c++17 -fno-rtti -fno-exceptions -fno-builtin -fno-common -O2 -Wall -Wno-unused-parameter -g0)
xcrun clang++ "${FLAGS[@]}" -c FLMHPlatform.cpp -o "$OUT/hybridpm.o" 2>> "$OUT/build.err" || { cat "$OUT/build.err"; exit 1; }
# MacKernelSDK still declares Tahoe IOHIDDevice vtable slots 16/17 as reserved.
HID="$(xcrun --sdk macosx --show-sdk-path)/System/Library/Frameworks/Kernel.framework/Headers/IOKit/hid"
grep -q 'ReservedUsed(IOHIDDevice, 17)' "$HID/IOHIDDevice.h" || { echo 'STOP: need Tahoe Kernel.framework HID headers' >&2; exit 1; }
xcrun clang++ "${FLAGS[@]}" -isystem "$HID" -c FLMHSmcSensors.cpp -o "$OUT/smc.o" 2>> "$OUT/build.err" || { cat "$OUT/build.err"; exit 1; }
xcrun clang++ "${FLAGS[@]}" -Wno-sign-conversion -Wno-shadow -c "$SDK/Library/plugin_start.cpp" -o "$OUT/plugin_start.o" 2>> "$OUT/build.err" || { cat "$OUT/build.err"; exit 1; }
xcrun clang++ -arch x86_64 -mmacosx-version-min=15.0 -fapple-kext -nostdlib -Xlinker -kext -L"$MKSDK/Library/x86_64" -lkmodc++ -lkmod -lcc_kext \
  "$OUT/hybridpm.o" "$OUT/smc.o" "$OUT/plugin_start.o" -o "$OUT/FLMHPlatform.kext/Contents/MacOS/FLMHPlatform" 2> "$OUT/link.err" || { cat "$OUT/link.err"; exit 1; }
cp Info.plist "$OUT/FLMHPlatform.kext/Contents/Info.plist"
# no _kmod_info = the kernel and OpenCore silently skip the kext (the first 0.1.0 trial boot, 2026-12-10)
nm "$OUT/FLMHPlatform.kext/Contents/MacOS/FLMHPlatform" | grep -q " D _kmod_info$" || { echo "STOP: no _kmod_info in the binary" >&2; exit 1; }
codesign -f -s - "$OUT/FLMHPlatform.kext" >/dev/null || { echo "STOP: codesign failed for $OUT/FLMHPlatform.kext" >&2; exit 1; }
echo "FLMHPlatform $(shasum -a 256 "$OUT/FLMHPlatform.kext/Contents/MacOS/FLMHPlatform" | cut -c1-12) $(stat -f %z "$OUT/FLMHPlatform.kext/Contents/MacOS/FLMHPlatform") B, warnings $(grep -c ': warning:' "$OUT/build.err" || true)"
