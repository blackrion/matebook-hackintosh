#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
cd "$(dirname "$0")/../.."
source native-platform/scripts/native_build.sh
(( $# <= 1 )) || exit 64
case ${1:-} in
    --fast|--offline|"") ;;
    *) exit 64 ;;
esac
export PYTHONDONTWRITEBYTECODE=1
root=/tmp/native-media-proto
mkdir -p "$root"
out=$(mktemp -d "$root/run.XXXXXXXX")
echo "Evidence $out"
cc=(native_binary "$native_cc" -std=c11 -arch x86_64 -O2 -Wall -Wextra -Werror)
source native-media/scripts/offline_sources.sh
src=${MESA_SRC:-/tmp/mesa-brw-src}/src
xml=$src/intel/genxml
python3 "$xml/gen_pack_header.py" --engines video --pack "$xml/gen125.xml" > "$out/gen125_pack.h"
vdbox=native-media/vdbox
native_queue "${cc[@]}" "$vdbox"/{test_dpb,dpb}.c -o "$out/test_dpb"
native_queue "${cc[@]}" "$vdbox/test.c" -o "$out/test"
native_queue "${cc[@]}" "$vdbox"/{mfx_cli,xe_lpm}.c -o "$out/xe_lpm"
native_queue "${cc[@]}" "$vdbox"/{test_hcp,hevc_hcp}.c -o "$out/test_hcp"
native_queue "${cc[@]}" "$vdbox"/{test_avp_vebox,av1_avp,vebox}.c -o "$out/test_avp_vebox"
native_queue "${cc[@]}" "$vdbox"/{test_encode,encode_pak}.c -o "$out/test_encode"
native_queue "${cc[@]}" "$vdbox"/{test_encode_session,encode_session,encode_pak}.c -o "$out/test_encode_session"
san=(-O1 -fsanitize=address,undefined -fno-sanitize-recover=all)
native_queue "${cc[@]}" "${san[@]}" "$vdbox"/{test_c1,xe_lpm}.c -o "$out/test_c1"
native_wait
"$out/test_dpb"
"$out/test"
"$out/test_hcp" > "$out/hcp.bin"
"$out/test_avp_vebox" > "$out/layout.bin"
"$out/test_encode" > "$out/encode.bin"
"$out/test_encode_session" > "$out/session.bin"
"$out/test_c1" > "$out/c1.bin"
# Offline Intel field oracle at 8d86c52. No live parameters or executable mapping.
echo "b1516d4d6cf40472a6f093e43827e6b15559b8babfd264705bb8be1e955757d0  $out/c1.bin" | shasum -a 256 -c -
if [[ -n ${INTEL_MEDIA_SRC:-} ]]; then
    agnostic=$INTEL_MEDIA_SRC/media_softlet/agnostic
    hw=$agnostic/Xe_M_plus/Xe_LPM_plus/hw
    # MFX .cpp only uses MOS_ZeroMemory, supplied in the test translation unit.
    touch "$out/mos_utilities.h"
    native_queue native_binary "$native_cxx" -std=c++17 -arch x86_64 -Wall -Wextra -Werror "${san[@]}" \
        -isystem "$agnostic/common/hw" -isystem "$agnostic/common/shared/classtrace" \
        -isystem "$hw/vdbox" -isystem "$agnostic/Xe_M_plus/Xe_LPM_plus_base/hw" -I"$out" \
        "$vdbox/intel_c1.cpp" -o "$out/intel_c1"
    native_queue native_binary "$native_cxx" -std=c++17 -Wall -Wextra -Werror -isystem "$agnostic/common/hw" \
        -isystem "$agnostic/common/shared/classtrace" -isystem "$hw/vdbox" -I"$out" \
        "$vdbox/intel_encode.cpp" -o "$out/intel_encode"
    native_queue native_binary "$native_cxx" -std=c++17 -Wall -Wextra -Werror -isystem "$agnostic/common/hw" \
        -isystem "$agnostic/common/shared/classtrace" -isystem "$hw" -isystem "$hw/vdbox" \
        "$vdbox/intel_avp_vebox.cpp" -o "$out/intel_layout"
    native_queue native_binary "$native_cxx" -std=c++17 -Wall -Wextra -Werror -isystem "$agnostic/common/hw" \
        -isystem "$agnostic/Xe_M_plus/Xe_LPM_plus/hw/vdbox" \
        "$vdbox/intel_hcp.cpp" -o "$out/intel_hcp"
    native_wait
    "$out/intel_c1" > "$out/intel_c1.bin"
    cmp "$out/intel_c1.bin" "$out/c1.bin"
    echo 'Level A conditional AVC Tile4 model 315/315 DWORD PASS (no submission)'
    "$out/intel_encode" > "$out/intel_encode.bin"
    cmp "$out/intel_encode.bin" "$out/encode.bin"
    "$out/intel_encode" session > "$out/intel_session.bin"
    cmp "$out/intel_session.bin" "$out/session.bin"
    echo 'Intel Xe_LPM_plus AVC/Main/Main10 IDR+P 1511/1511 DWORD PASS'
    echo 'Intel Xe_LPM_plus AVC PAK 84/84 HEVC Main 122/122 Main10 122/122 DWORD PASS'
    "$out/intel_layout" > "$out/intel_layout.bin"
    "$out/intel_layout" color > "$out/intel_color.bin"
    echo "0c8adcf6e5627462c400bd8c05f5ab2df687728f8976006c6f439ab34b8c344e  $out/intel_color.bin" | shasum -a 256 -c -
    cmp "$out/intel_layout.bin" "$out/layout.bin"
    echo 'Intel Xe_LPM_plus AVP 325/325 x2 VEBOX 44/44 x6 DWORD PASS'
    "$out/intel_hcp" > "$out/intel.bin"
    cmp "$out/intel.bin" "$out/hcp.bin"
    echo 'Intel Xe_LPM_plus HCP + VD_PIPELINE_FLUSH Main 221/221 Main10 221/221 DWORD PASS'
fi
echo "e6975301f41c3ba3f19e496baca9850bd5c97d24ef166c19ebb917b458610357  $out/encode.bin" | shasum -a 256 -c -
# Pinned output from intel_avp_vebox.cpp including reserved fields.
echo "d4745b141895a09ae289caad693ef0d25133328867ca855801ea73d90c72c1f5  $out/layout.bin" | shasum -a 256 -c -
# Pinned output from intel_hcp.cpp against 8d86c52, including all reserved words.
echo "bcb2acbafb131ffe4d706eb65aa6e55a34b2e741ee50f93e5c86ee4b4b0284c6  $out/hcp.bin" | shasum -a 256 -c -
for tool in frame decode; do
    native_queue "${cc[@]}" "native-media/vdbox/$tool.c" -o "$out/$tool"
done
native_queue "${cc[@]}" -isystem "$out" -isystem "$src" -isystem "$xml" -isystem "$src/../include" \
    native-media/vdbox/reference.c -o "$out/reference"
native_wait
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
python3 "$vdbox/hevc_frame.py" > "$out/frame.265"
python3 "$vdbox/hevc_frame.py" main10 > "$out/main10.265"
python3 "$vdbox/verify_encode.py" "$out"
native-media/scripts/audit_media.sh static "$out/" \
    "$out"/{test,test_dpb,test_c1,test_encode,test_encode_session,test_hcp,test_avp_vebox,frame,decode,reference,xe_lpm}
if [[ ${1:-} == --fast ]]; then
    exec bash native-media/scripts/build_stage2_avd.sh --fast
fi
echo "Offline VDBOX packet comparisons PASS"
