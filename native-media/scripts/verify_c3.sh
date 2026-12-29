#!/bin/bash
# SPDX-License-Identifier: MIT
# Offline packer differential only. No device access or submission.
set -euo pipefail
cd "$(dirname "$0")/../.."
source native-platform/scripts/native_build.sh
export PYTHONDONTWRITEBYTECODE=1
source native-media/scripts/offline_sources.sh
mesa=$MESA_SRC
gen=$mesa/src/intel/genxml
python3 native-media/vdbox/pipe_layout.py "${INTEL_MEDIA_SRC:?set INTEL_MEDIA_SRC}" "$gen"
agnostic=${INTEL_MEDIA_SRC:?set INTEL_MEDIA_SRC}/media_softlet/agnostic
python3 native-media/vdbox/gt1_truth.py "$INTEL_MEDIA_SRC" "${INTEL_GMM_SRC:?set INTEL_GMM_SRC}"
out=$(mktemp -d /tmp/native-media-c3.XXXXXXXX)
echo "Evidence $out"
python3 "$gen/gen_pack_header.py" --engines video --pack \
    --include-symbols MFX_PIPE_BUF_ADDR_STATE,MEMORYADDRESSATTRIBUTES,HEVC_ARBITRATION_PRIORITY \
    "$gen/gen125.xml" >"$out/pack.h"
san=(-arch x86_64 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all)
native_queue native_binary "$native_cc" "${san[@]}" -std=c11 -I"$out" -I"$mesa/src" -I"$mesa/include" -I"$gen" \
    native-media/vdbox/mesa_dw51.c -o "$out/mesa"
touch "$out/mos_utilities.h"
native_queue native_binary "$native_cxx" "${san[@]}" -std=c++17 -I"$out" -isystem "$agnostic/common/hw" \
    -isystem "$agnostic/common/shared/classtrace" \
    -isystem "$agnostic/Xe_M_plus/Xe_LPM_plus/hw/vdbox" \
    native-media/vdbox/intel_dw51.cpp -o "$out/intel"
native_wait
"$out/mesa" >"$out/mesa.words"
"$out/intel" >"$out/intel.words"
cmp "$out/mesa.words" "$out/intel.words"
echo "DW51 identical low-seven-bit packing for inputs 1..127. Policy and packet length differ. NO EXEC."
