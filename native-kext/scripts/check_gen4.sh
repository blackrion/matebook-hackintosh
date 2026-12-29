# SPDX-License-Identifier: MIT
# Sourced after the production bundle audit. Rebuild the driver and compiler
# with instrumentation separately so the review package stays unchanged.
(
set -euo pipefail
xcrun -sdk macosx metal -Wall -Wextra -Werror -c ../native-metal/tests/generic_v4.metal \
    -Dstreams="${XE_REFLECT_TAG}streams" -Dfilters="${XE_REFLECT_TAG}filters" -o build/gen4.air
xcrun -sdk macosx metallib build/gen4.air -o build/gen4.metallib
test_flags=("${flags[@]}" "${includes[@]}" -fobjc-arc -framework Metal -framework Foundation -framework IOSurface -framework IOKit)
"${compile_c[@]}" "${flags[@]}" "${includes[@]}" -fobjc-arc -c tests/gen4.m -o build/gen4.o
"$cc" "${test_flags[@]}" build/gen4.o -o build/gen4
leaks --atExit -- build/gen4 "$bundle" build/gen4.metallib > build/gen4.log 2>&1 || { cat build/gen4.log; exit 1; }
grep -F 'DWORDs passed' build/gen4.log
grep -F '0 leaks for 0 total leaked bytes.' build/gen4.log
san=(-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer)
checked="$PWD/build/checked/XeMTLDriver.bundle"
mkdir -p "$checked/Contents/MacOS"
cp XeMTLDriver/Info.plist "$checked/Contents/"
checked_objects=()
for src in "${compiler_sources[@]}"; do
    obj="build/checked/${src##*/}.o"
    spawn "${compile_c[@]}" "${flags[@]}" "${san[@]}" -std=c11 -isystem ../intelxe-mtl/kernel/IntelXe/uapi \
        "${includes[@]}" -c "../native-metal/$src.c" -o "$obj"
    checked_objects+=("$obj")
done
spawn "${compile_c[@]}" "${flags[@]}" "${includes[@]}" "${san[@]}" -fobjc-arc -DXE_PROTOTYPE_TESTS -Ibuild -c XeMTLDriver/XeMTLDevice.m -o build/checked/XeMTLDevice.o
drain
"$cc" "${test_flags[@]}" "${san[@]}" -bundle build/checked/XeMTLDevice.o \
    "${checked_objects[@]}" "${objects[@]:${#compiler_sources[@]}}" "${libs[@]}" -Wl,-dead_strip \
    -o "$checked/Contents/MacOS/XeMTLDriver"
codesign --force --sign - "$checked"
"${compile_c[@]}" "${flags[@]}" "${includes[@]}" -fobjc-arc "${san[@]}" -c tests/gen4.m -o build/checked/gen4.o
"$cc" "${test_flags[@]}" "${san[@]}" build/checked/gen4.o -o build/checked/gen4
build/checked/gen4 "$checked" build/gen4.metallib
)
