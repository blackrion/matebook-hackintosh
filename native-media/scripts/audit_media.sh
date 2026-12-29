#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
export LC_ALL=C
deny='libav(codec|util|format|device|filter|resample)|libsw(scale|resample)|libpostproc|ffmpeg|vulkan|libanv|libvk|libspv|MoltenVK|NVMTLDriver|Metal|LLVM|GPUCompiler|spir[-_]?v'
symbols='_MTL|_vk[A-Z]|_anv_|_av(codec|util|format|device|filter|io|resample|_)|_sw[rs]_|_spv|_MPS[A-Z]|_postproc_|_avpriv_'
[[ $1 == static ]] || exit 64
prefix=$2
shift 2
(( $# > 0 ))
otool -L "$@" | tee "${prefix}deps"
nm -u "$@" >"${prefix}imports"
test -s "${prefix}deps"
# Exclude tool headings containing the path of the binary under test.
awk '!/:$/' "${prefix}deps" "${prefix}imports" >"${prefix}audit"
if grep -Ei "$deny|$symbols" "${prefix}audit" >&2; then
    exit 1
else
    test $? = 1  # grep errors also fail the audit
fi
