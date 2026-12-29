#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/build_common.sh
mode_host=full
case "$#:${1:-}" in
    0:) ;;
    1:--fast)
        [[ ${XE_METAL_LIVE:-0} == 0 ]] || { echo "--fast is offline only" >&2; exit 2; }
        mode_host=fast
        echo "FAST offline subset only, ineligible for signoff" ;;
    *) echo "usage: $0 [--fast]" >&2; exit 2 ;;
esac
K=/Library/Developer/KDKs/KDK_26.7.3_25G342.kdk
[[ $(sw_vers -buildVersion) == 25G342 && $(uname -m) == x86_64 &&
   $(plutil -extract ProductBuildVersion raw "$K/System/Library/CoreServices/SystemVersion.plist") == 25G342 ]] ||
    { echo "Requires x86_64 Tahoe 25G342 and matching KDK" >&2; exit 1; }
mkdir -p build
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
flags=(-arch x86_64 -Wall -Wextra -Werror -O2)
kernel_flags=( "${flags[@]}" -std=c++17 -mkernel -fapple-kext -fno-exceptions -fno-rtti \
        -DKERNEL -nostdinc -isystem "$sdk/System/Library/Frameworks/Kernel.framework/Headers" \
        -isystem "$("$cc" -print-resource-dir)/include" -Iabi/25G342)
python3 -B tests/va_contract.py
python3 -B tests/test_preflight.py
python3 -B tests/test_tier3_blackbox.py
va=$(python3 -B scripts/va_contract.py)
source scripts/compiler.sh
# Keep scene-specific objects and the M1 transport out of the installed bundle.
live_objects=("${objects[@]}")
"$cc" "${flags[@]}" -std=c11 "${includes[@]}" -UNDEBUG -Ibuild tests/pipeline_relocation.c "${live_objects[@]}" "${libs[@]}" -o build/pipeline_relocation
build/pipeline_relocation
xxd -i < build/msaa4x.metallib > build/resolve.inc
spawn "${compile_c[@]}" "${flags[@]}" -std=c11 "${includes[@]}" -isystem ../intelxe-mtl/kernel/IntelXe/uapi \
    -c XeMTLDriver/XeTransport.c -o build/XeTransport.o
spawn "${compile_c[@]}" "${flags[@]}" -std=c11 -c XeMTLDriver/IOAccel.c -o build/IOAccel.o
spawn "${compile_c[@]}" "${flags[@]}" -std=c11 -c XeMTLDriver/Native.c -o build/Native.o
for layout in HDR Quartz MSAA GLASS VOLUME GRAPH; do
    spawn "${compile_c[@]}" "${flags[@]}" -std=c11 "${includes[@]}" -isystem ../intelxe-mtl/kernel/IntelXe/uapi \
        "-DNM_$layout" -c XeMTLDriver/Quad.c -o "build/$layout.o"
    objects+=("build/$layout.o")
done
spawn "${compile_c[@]}" "${flags[@]}" -fobjc-arc "${includes[@]}" -Ibuild -c XeMTLDriver/XeMTLDevice.m -o build/XeMTLDevice.o
spawn "${compile_c[@]}" "${flags[@]}" -fobjc-arc "${includes[@]}" -Ibuild -DXE_PROTOTYPE_TESTS -c XeMTLDriver/XeMTLDevice.m -o build/PrototypeDevice.o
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
objects+=(build/XeTransport.o build/IOAccel.o build/Native.o)
"$cc" "${flags[@]}" -std=c11 tools/xe_m1_live_probe.c build/Native.o build/IOAccel.o \
    -framework IOKit -framework CoreFoundation -o build/xe_m1_live_probe
codesign --force --sign - build/xe_m1_live_probe
codesign --verify --strict build/xe_m1_live_probe
"$cc" "${flags[@]}" -fobjc-arc -Ibuild tests/xe_metal_live_probe.m \
    -framework Metal -framework Foundation -framework IOSurface -framework IOKit -o build/xe_metal_live_probe
codesign --force --sign - build/xe_metal_live_probe
codesign --verify --strict build/xe_metal_live_probe
status=0
XE_MTL_LIVE=0 build/xe_metal_live_probe --stage all || status=$?
[[ $status == 77 ]]
build_metal_bundle() {
    local destination=$1 bin="$1/Contents/MacOS/XeMTLDriver"
    shift
    mkdir -p "$(dirname "$bin")"
    cp XeMTLDriver/Info.plist "$destination/Contents/"
    "$cc" "${flags[@]}" -fobjc-arc -bundle "$@" "${libs[@]}" -Wl,-dead_strip \
        -framework Metal -framework Foundation -framework IOSurface -framework IOKit -o "$bin"
    codesign --force --sign - "$destination"
    codesign --verify --strict "$destination"
    source scripts/check_metal.sh
}
live_bundle="$PWD/build/XeMTLDriver.bundle"
bundle="$PWD/build/prototype/XeMTLDriver.bundle"
bin="$bundle/Contents/MacOS/XeMTLDriver"
build_metal_bundle "$bundle" build/PrototypeDevice.o "${objects[@]}"
build_metal_bundle "$live_bundle" build/XeMTLDevice.o "${live_objects[@]}"
"$cc" "${flags[@]}" -std=c11 tests/m1_compile.c -o build/m1_compile
build/m1_compile "$bin"
if [[ $mode_host == full ]]; then
    source scripts/check_gen4.sh
    export XE_REFLECTED_FIXTURES=1
fi
"$cc" "${flags[@]}" -fobjc-arc -UNDEBUG -Ibuild tests/metal_replay.m \
    -framework Metal -framework Foundation -o build/metal_replay
build/metal_replay "$live_bundle" build/metal.exec
"$cc" "${flags[@]}" -fobjc-arc -UNDEBUG tests/metal_resources.m \
    -framework Metal -framework Foundation -framework IOSurface -o build/metal_resources
build/metal_resources "$live_bundle"
XE_METAL_REPLAY="$PWD/build/metal.exec" XE_BATCH_FIXTURES=1 host_tests "$mode_host"
"${compile_c[@]}" "${flags[@]}" -fobjc-arc -c abi/25G342/verify_metal.m -o build/verify_metal.o
"$cc" "${flags[@]}" -fobjc-arc build/verify_metal.o \
    -framework Foundation -framework Metal -o build/verify_metal
# Fresh private directory so first compilation and cross-process reuse
# are both observable even on a machine that has run this gate before.
export XE_ISA_CACHE_DIR
XE_ISA_CACHE_DIR=$(mktemp -d "$PWD/build/cache.XXXXXXXX")
trap 'cleanup_jobs; rm -rf "$XE_ISA_CACHE_DIR"' EXIT
build/verify_metal "$bundle" 25G342 | tee build/cold.log
build/verify_metal "$bundle" 25G342 > build/disk.log
grep -q 'Compute ISA source=0' build/cold.log
grep -q 'Compute ISA source=1' build/disk.log
[[ $(grep -c 'Render ISA source=compiled' build/cold.log) == 3 ]]
[[ $(grep -c 'Render ISA source=disk' build/disk.log) == 3 ]]
diff <(grep SHA256= build/cold.log) <(grep SHA256= build/disk.log)
echo "Cross-process disk cache: compute + 3 linked pairs identical"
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
"${compile_c[@]}" "${flags[@]}" -fobjc-arc -c tests/verify_metal_live.m -o build/verify_metal_live.o
"$cc" "${flags[@]}" -fobjc-arc build/verify_metal_live.o \
    -framework Foundation -framework Metal -framework IOSurface -o build/verify_metal_live
build/verify_metal_live "$bundle" reject
build/verify_metal_live "$bundle" offline | tee build/advanced-cold.log
# A second process must restore the additional linked pairs and all walkers.
build/verify_metal_live "$bundle" offline > build/advanced-hot.log
[[ $(grep -c 'Render ISA source=compiled' build/advanced-cold.log) -ge 4 ]]
[[ $(grep -c 'Render ISA source=disk' build/advanced-hot.log) == 17 ]]
test "$(grep -c 'Compute ISA source=1' build/advanced-hot.log)" -eq 16
grep -q 'SkyLight PSO memory hit' build/advanced-hot.log

# Separate processes and empty cache directories. Strict hits must never
# consult the ordinary memory or disk pipeline caches.
export XE_ARCHIVE_PATH="$XE_ISA_CACHE_DIR/pipelines.xe"
mkdir -m 700 "$XE_ISA_CACHE_DIR"/{cold,strict}
XE_ISA_CACHE_DIR="$XE_ISA_CACHE_DIR/cold" build/verify_metal_live "$bundle" archive-build | tee build/archive-cold.log
test "$(grep -c 'Compute ISA source=0' build/archive-cold.log)" -eq 3
grep -q 'Render ISA source=compiled' build/archive-cold.log
XE_ISA_CACHE_DIR="$XE_ISA_CACHE_DIR/strict" build/verify_metal_live "$bundle" archive-check | tee build/archive-check.log
grep -q 'Render ISA source=archive' build/archive-check.log
if grep -E 'Compute ISA source=|Render ISA source=(disk|compiled)' build/archive-check.log; then exit 1; fi
test -z "$(ls -A "$XE_ISA_CACHE_DIR/strict")"

source scripts/check_validation.sh
# Exercise the actual package as well as the separate prototype fixtures.
validate_metal native-replay build/metal_replay "$live_bundle" build/validation-metal.exec
cmp build/metal.exec build/validation-metal.exec
validate_metal native-resources build/metal_resources "$live_bundle"
if [[ $mode_host == full ]]; then
    for stage_mode in 0 1; do
        XE_STAGE_ALLOW_START=$stage_mode XE_REVIEW_DIR="$job_dir" bash scripts/stage_usb_package.sh
    done
fi

# Only the explicitly requested hardware gate opens the prototype service.
if [[ ${XE_METAL_LIVE:-0} == 1 ]]; then
    "${compile_c[@]}" "${flags[@]}" "${includes[@]}" -c tests/handshake.c -o build/handshake.o
    "$cc" "${flags[@]}" build/handshake.o -framework IOKit -o build/handshake
    cd ..
    out="$PWD/native-kext/build"
    python3 -B native-kext/scripts/gpu_counters.py | tee "$out/before"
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
    for stage in compute render tile4 ipc-render ipc-tile4 tex_blend ubo mrt slm storage sky hdr atomic quartz ci relay stress msaa simd16 simd32 glass constants array indirect heap volume cube arguments sdf archive ci-chain visible graph async nv12 p010 column reflected; do
        status=0
        if [[ $stage == ipc-* ]]; then
            cross_process "${stage#ipc-}" || status=$?
        elif [[ $stage == archive ]]; then
            (cd native-kext && XE_ISA_CACHE_DIR="$XE_ISA_CACHE_DIR/strict" build/verify_metal_live "$bundle" archive) > "$out/archive.log" 2>&1 || status=$?
            cat "$out/archive.log"
            if grep -E 'Compute ISA source=|Render ISA source=(disk|compiled)' "$out/archive.log"; then status=1; fi
            test -z "$(ls -A "$XE_ISA_CACHE_DIR/strict")" || status=1
        elif [[ $stage == simd* ]]; then
            (cd native-kext && INTEL_SIMD_DEBUG="cs${stage#simd}" \
                build/verify_metal_live "$bundle" "$stage") || status=$?
        elif [[ $stage == heap || $stage == constants ]]; then
            (cd native-kext && leaks --atExit -- build/verify_metal_live "$bundle" "$stage") > "$out/$stage.log" 2>&1 || status=$?
            cat "$out/$stage.log"
            grep -q '0 leaks for 0 total leaked bytes.' "$out/$stage.log" || status=1
            [[ $(grep -c 'Compute ISA source=2' "$out/$stage.log") -ge 2 ]] || status=1
        elif [[ $stage == async || $stage == visible || $stage == graph || $stage == nv12 || $stage == p010 || $stage == column || $stage == reflected ]]; then
            (cd native-kext && XE_ISA_CACHE_DIR=$(mktemp -d "$XE_ISA_CACHE_DIR/$stage.XXXXXXXX") \
                leaks --atExit -- build/verify_metal_live "$bundle" "$stage") > "$out/$stage.log" 2>&1 || status=$?
            cat "$out/$stage.log"
            grep -q '0 leaks for 0 total leaked bytes.' "$out/$stage.log" || status=1
            if [[ $stage == reflected ]]; then
                [[ $(grep -c '^nm_encode CCS0 ' "$out/$stage.log") == 2 &&
                   $(grep -c '^nm_encode RCS0 ' "$out/$stage.log") == 4 ]] || status=1
            fi
        elif [[ $stage == relay ]]; then
            (cd native-kext && leaks --atExit -- build/verify_metal_live "$bundle" relay) > "$out/relay.log" 2>&1 || status=$?
            cat "$out/relay.log"
            for result in 'BCS0 Linear -> Tile4 65536/65536 exact' 'BCS0 Tile4 -> Linear 65536/65536 exact' \
                'RCS0 Tile4 S8 plane 65536/65536 exact' 'RCS0 S8 REPLACE/EQUAL 65536/65536 exact' \
                'CCS0 batchNormSimpleBufferCopy 4096/4096 bitwise max_err=0' \
                'CCS0 batchNormSimpleBufferFillFloat 4096/4096 bitwise max_err=0' \
                'BCS0 buffer 16384 bytes exact, three queues event=5' 'Metal object lifecycle passed'; do
                grep -Fxq "$result" "$out/relay.log" || status=1
            done
            grep -q '0 leaks for 0 total leaked bytes.' "$out/relay.log" || status=1
        elif [[ $stage == stress ]]; then
            (cd native-kext && XE_ISA_CACHE_DIR=$(mktemp -d "$XE_ISA_CACHE_DIR/stress.XXXXXXXX") \
                leaks --atExit -- build/verify_metal_live "$bundle" stress) > "$out/stress.log" 2>&1 || status=$?
            cat "$out/stress.log"
            grep -q '0 leaks for 0 total leaked bytes.' "$out/stress.log" || status=1
            [[ $(grep -c 'Compute ISA source=2' "$out/stress.log") == 79 ]] || status=1
            [[ $(grep -c 'Compute ISA source=0' "$out/stress.log") == 1 ]] || status=1
            [[ $(grep -c 'CCS0 atomic 4096 exact 16/16' "$out/stress.log") == 80 ]] || status=1
        else
            (cd native-kext && build/verify_metal_live "$bundle" "$stage") || status=$?
        fi
        python3 -B native-kext/scripts/gpu_counters.py | tee "$out/after-$stage"
        python3 -B native-metal/tests/check_counters.py "$out/before" "$out/after-$stage"
        [[ $status == 0 ]] || exit "$status"
    done
fi
