#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/build_common.sh
mode_host=full
case "$#:${1:-}" in
    0:) ;;
    1:--fast)
        mode_host=fast
        echo "FAST offline subset only, ineligible for signoff" ;;
    *) echo "usage: $0 [--fast]" >&2; exit 2 ;;
esac
K=/Library/Developer/KDKs/KDK_26.7.3_25G342.kdk
[[ $(sw_vers -buildVersion) == 25G342 && $(uname -m) == x86_64 &&
   $(plutil -extract ProductBuildVersion raw "$K/System/Library/CoreServices/SystemVersion.plist") == 25G342 ]] ||
    { echo "Requires x86_64 Tahoe 25G342 and matching KDK" >&2; exit 1; }
if [[ -z ${XE_GUC_CSS:-} ]]; then
    XE_GUC_CSS=../intelxe-mtl/firmware/mtl_guc_70.bin
    if [[ ! -f $XE_GUC_CSS ]] && common=$(git rev-parse --path-format=absolute --git-common-dir); then
        XE_GUC_CSS="$(dirname "$common")/intelxe-mtl/firmware/mtl_guc_70.bin"
    fi
fi
# Only the isolated binary carries firmware. Generate from the verified bytes.
python3 - "$XE_GUC_CSS" <<'END'
import hashlib, pathlib, sys
data = pathlib.Path(sys.argv[1]).read_bytes()
manifest = pathlib.Path("../intelxe-mtl/firmware/probe-guc.sha256").read_text()
expected, = [line.split()[0] for line in manifest.splitlines() if "i915/mtl_guc_70.bin" in line]
if len(data) != 320320 or hashlib.sha256(data).hexdigest() != expected:
    sys.exit("Invalid 70.53.0 CSS")
pathlib.Path("build/mtl_css.inc").write_text("\n".join(
    ",".join(map(str, data[i:i+32])) + "," for i in range(0,len(data),32)))
END
sdk=$SDKROOT
# Only the Family2 probes and device factory call IOKit. Offline packers do not.
iokit="$sdk/System/Library/Frameworks/IOKit.framework/IOKit.tbd"
flags=(-arch x86_64 -Wall -Wextra -Werror -O2)
kernel_flags=( "${flags[@]}" -std=c++17 -mkernel -fapple-kext -fno-exceptions -fno-rtti \
        -DKERNEL -nostdinc -isystem "$sdk/System/Library/Frameworks/Kernel.framework/Headers" \
        -isystem "$("$cc" -print-resource-dir)/include" -Iabi/25G342 -Ibuild)
python3 -B tests/va_contract.py
python3 -B tests/test_preflight.py
python3 -B tests/test_tier3_blackbox.py
va=$(python3 -B scripts/va_contract.py)
source scripts/compiler.sh
"$cc" "${flags[@]}" -std=c11 "${includes[@]}" -UNDEBUG -Ibuild tests/pipeline_relocation.c "${objects[@]}" "${libs[@]}" -o build/pipeline_relocation
build/pipeline_relocation
spawn "${compile_c[@]}" "${flags[@]}" -std=c11 -c XeMTLDriver/IOAccel.c -o build/IOAccel.o
spawn "${compile_c[@]}" "${flags[@]}" -std=c11 -c XeMTLDriver/Native.c -o build/Native.o
spawn "${compile_c[@]}" "${flags[@]}" -fobjc-arc "${includes[@]}" -c XeMTLDriver/XeMTLDevice.m -o build/XeMTLDevice.o
drain
source scripts/encode_batches.sh
python3 -B scripts/sealed_profiles.py
for mode in 0 1; do
    # The platform gate requires the disabled x86_64 leaf to be xor/ret.
    out=build
    leaf=(-momit-leaf-frame-pointer)
    if [[ $mode == 1 ]]; then out=build/isolated; leaf=(-mno-omit-leaf-frame-pointer -DXE_VA_VERIFIED="$va"); fi
    mkdir -p "$out"
    echo "XE_ALLOW_LIVE_HW_START=$mode"
    for n in XeGraphics XeFramebuffer; do
        for file in "$n"/{core,hw}/*.cpp; do
            spawn "${compile_cpp[@]}" "${kernel_flags[@]}" -DXE_ALLOW_LIVE_HW_START=$mode -c "$file" -o "$out/$(basename "$file" .cpp).o"
        done
        spawn "$cxx" "${kernel_flags[@]}" -DXE_ALLOW_LIVE_HW_START=$mode "${leaf[@]}" -S "$n/$n.cpp" -o "$out/$n.s"
    done
    drain
    python3 -B abi/25G342/verify.py "$K" "$out"
done
export XE_GUC_CSS
expected=$(awk '/i915\/mtl_guc_70.bin/{print $1}' ../intelxe-mtl/firmware/probe-guc.sha256)
[[ $(shasum -a 256 "$XE_GUC_CSS" | cut -d' ' -f1) == "$expected" ]]
(cd ../matebook14-native/tests && python3 -B -m unittest test_references test_asset_hygiene)
"$cc" "${flags[@]}" -std=c11 "${includes[@]}" -Ibuild tools/xe_m1_live_probe.c build/Native.o build/IOAccel.o \
    "${libs[@]}" -Wl,-dead_strip -framework CoreFoundation "$iokit" -o build/xe_m1_live_probe
codesign --force --sign - build/xe_m1_live_probe
codesign --verify --strict build/xe_m1_live_probe
"$cc" "${flags[@]}" -fobjc-arc -Ibuild tests/xe_metal_live_probe.m \
    -framework Metal -framework Foundation -framework IOSurface "$iokit" -o build/xe_metal_live_probe
codesign --force --sign - build/xe_metal_live_probe
codesign --verify --strict build/xe_metal_live_probe
status=0
XE_MTL_LIVE=0 build/xe_metal_live_probe --stage all || status=$?
[[ $status == 77 ]]
bundle="$PWD/build/XeMTLDriver.bundle"
bin="$bundle/Contents/MacOS/XeMTLDriver"
mkdir -p "$(dirname "$bin")"
cp XeMTLDriver/Info.plist "$bundle/Contents/"
"$cc" "${flags[@]}" -fobjc-arc -bundle build/XeMTLDevice.o "${objects[@]}" "${libs[@]}" -Wl,-dead_strip \
    -framework Metal -framework Foundation -framework IOSurface "$iokit" -o "$bin"
codesign --force --sign - "$bundle"
codesign --verify --strict "$bundle"
source scripts/check_metal.sh
"$cc" "${flags[@]}" -std=c11 "${includes[@]}" -UNDEBUG -Ibuild tests/m1_compile.c "${libs[@]}" -Wl,-dead_strip -o build/m1_compile
build/m1_compile "$bin"
build/xe_m1_live_probe --verify-bundle "$bin"
"$cc" "${flags[@]}" -fobjc-arc -UNDEBUG -Ibuild tests/metal_replay.m \
    -framework Metal -framework Foundation -o build/metal_replay
build/metal_replay "$bundle" build/metal.exec
mesa_src="$(python3 -B -c 'import sys; sys.path.insert(0,"../native-metal/scripts"); import mesa_brw; print(mesa_brw.mesa()[0])')"
dec_dir="$mesa_src/src/intel/decoder"
for dec_file in intel_decoder intel_batch_decoder intel_batch_decoder_gen; do
    spawn "${compile_c[@]}" "${flags[@]}" -std=c11 -Wno-override-init -Wno-unused-parameter -Wno-sign-compare \
        "${includes[@]}" -c "$dec_dir/$dec_file.c" -o "build/$dec_file.o"
done
spawn "${compile_c[@]}" "${flags[@]}" -std=c11 "${includes[@]}" -c tools/xe_batch_decode.c -o build/xe_batch_decode.o
drain
"$cc" "${flags[@]}" build/xe_batch_decode.o build/intel_decoder.o build/intel_batch_decoder.o build/intel_batch_decoder_gen.o \
    "${libs[@]}" -lexpat -Wl,-dead_strip -o build/xe_batch_decode
build/xe_batch_decode --verify build/metal.exec "$mesa_src/src/intel/genxml"
"$cc" "${flags[@]}" -fobjc-arc -UNDEBUG tests/metal_resources.m \
    -framework Metal -framework Foundation -framework IOSurface -o build/metal_resources
build/metal_resources "$bundle"
XE_METAL_REPLAY="$PWD/build/metal.exec" XE_BATCH_FIXTURES=1 host_tests "$mode_host"
"${compile_c[@]}" "${flags[@]}" -fobjc-arc -c abi/25G342/verify_metal.m -o build/verify_metal.o
"$cc" "${flags[@]}" -fobjc-arc build/verify_metal.o \
    -framework Foundation -framework Metal -o build/verify_metal
build/verify_metal "$bundle" 25G342
source scripts/check_validation.sh
validate_metal native-replay build/metal_replay "$bundle" build/validation-metal.exec
cmp build/metal.exec build/validation-metal.exec
validate_metal native-resources build/metal_resources "$bundle"
if [[ $mode_host == full ]]; then
    for stage_mode in 0 1; do
        XE_STAGE_ALLOW_START=$stage_mode XE_REVIEW_DIR="$job_dir" bash scripts/stage_usb_package.sh
    done
fi
