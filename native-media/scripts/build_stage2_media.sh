#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
cd "$(dirname "$0")/../.."
export PYTHONDONTWRITEBYTECODE=1
root=/tmp/native-media-proto
mkdir -p "$root"
out=$(mktemp -d "$root/run.XXXXXXXX")
echo "Evidence $out"
cc=(clang -std=c11 -arch x86_64 -O2 -Wall -Wextra -Werror)
./hacktion counters | tee "$out/before"
"${cc[@]}" native-media/vdbox/test.c -o "$out/test"
"$out/test"
src=${MESA_SRC:-/tmp/mesa-brw-src}/src
xml=$src/intel/genxml
python3 "$xml/gen_pack_header.py" --engines video --pack "$xml/gen125.xml" > "$out/gen125_pack.h"
for tool in frame decode xe_lpm; do
    "${cc[@]}" "native-media/vdbox/$tool.c" -o "$out/$tool"
done
"${cc[@]}" -isystem "$out" -isystem "$src" -isystem "$xml" -isystem "$src/../include" \
    native-media/vdbox/reference.c -o "$out/reference"
"$out/frame" > "$out/frame.264"
"$out/decode" < "$out/frame.264" > "$out/decode.bin"
"$out/decode" --xe-lpm-plus < "$out/frame.264" > "$out/lpm.bin"
"$out/reference" > "$out/reference.bin"
for mode in short long; do
    "$out/xe_lpm" "$mode" > "$out/$mode.bin"
    "$out/xe_lpm" "$mode" internal > "$out/$mode-internal.bin"
done
if [[ -n ${INTEL_GMM_SRC:-} && -z ${INTEL_MEDIA_SRC:-} ]]; then
    echo "INTEL_GMM_SRC requires INTEL_MEDIA_SRC" >&2
    exit 1
fi
python3 native-media/vdbox/gt1_truth.py ${INTEL_MEDIA_SRC:+"$INTEL_MEDIA_SRC"}     ${INTEL_GMM_SRC:+"$INTEL_GMM_SRC"} | tee "$out/gt1-policy"
python3 native-media/vdbox/verify.py "$out" ${INTEL_MEDIA_SRC:+"$INTEL_MEDIA_SRC"}
"${cc[@]}" native-media/vdbox/vt_reference.c -framework VideoToolbox -framework CoreMedia \
    -framework CoreVideo -framework CoreFoundation -o "$out/vt_reference"
"$out/vt_reference" < "$out/frame.264" | tee "$out/vt.log"
"${cc[@]}" -Iintelxe-mtl/kernel/IntelXe/uapi native-media/xe_media/media_engines_live.c \
    -framework IOKit -framework CoreFoundation -framework IOSurface -o "$out/media"
otool -L "$out"/{test,frame,decode,reference,xe_lpm,vt_reference,media} | tee "$out/deps"
nm -u "$out"/{test,frame,decode,reference,xe_lpm,vt_reference,media} > "$out/imports"
deny='libav(codec|util|format)|ffmpeg|vulkan|libanv|NVMTLDriver|Metal|LLVM|GPUCompiler'
if grep -Ei "$deny|_MTL" "$out/deps" "$out/imports"; then exit 1; fi
cache=/System/Volumes/Preboot/Cryptexes/OS/System/Library/dyld/dyld_shared_cache_x86_64h
ipsw dyld extract "$cache" AppleGVA --no-locals -o "$out"
ipsw dyld extract "$cache" VideoToolbox --no-locals -o "$out"
python3 native-media/gva_whitelist/probe.py "$out/AppleGVA" "$out/VideoToolbox" | tee "$out/gva"
python3 -m unittest matebook14-native/tests/test_references.py matebook14-native/tests/test_asset_hygiene.py

# Reproduce transitive loads with an empty program on the same OS.
echo 'int main(void) { return 0; }' | "${cc[@]}" -x c - -framework IOKit -o "$out/control"
DYLD_PRINT_LIBRARIES=1 "$out/control" 2>"$out/control.dyld"
./hacktion counters > "$out/pre-live"
status=0
DYLD_PRINT_LIBRARIES=1 "$out/media" --live 2>"$out/media.dyld" | tee "$out/live" || status=$?
./hacktion counters | tee "$out/after"
if (( status )); then tail -20 "$out/media.dyld"; exit "$status"; fi
python3 - "$out" <<'PY'
import re
import sys
from pathlib import Path
root = Path(sys.argv[1])
for key in ("dispatch_faults", "missed_irq", "hang", "stall"):
    values = []
    for stage in ("before", "pre-live", "after"):
        match = re.search(r"\b" + key + r"[:=](0x[\da-fA-F]+|\d+(?:/\d+)?)\b",
                          (root / stage).read_text())
        if not match:
            sys.exit("Missing " + key)
        values.append(match[1])
    print(key, *values, "delta", int(values[-1], 0) - int(values[-2], 0)
          if key == "dispatch_faults" else ("unchanged" if len(set(values)) == 1 else "changed"))
    if len(set(values)) != 1:
        sys.exit("Changed " + key)
PY
for name in control media; do
    grep -q 'libSystem.B.dylib' "$out/$name.dyld"
    awk '/^dyld\[.*> \// {print $NF}' "$out/$name.dyld" | LC_ALL=C sort -u > "$out/$name.images"
    test -s "$out/$name.images"
    grep -Ei "$deny" "$out/$name.images" > "$out/$name.hits" || true
done
LC_ALL=C comm -13 "$out/control.hits" "$out/media.hits" > "$out/additional.hits"
if [[ -s "$out/media.hits" ]]; then
    echo "FAIL strict dyld audit. All matches in $out/media.hits, additional over IOKit in additional.hits" >&2
    cat "$out/media.hits" >&2
    exit 2
fi
