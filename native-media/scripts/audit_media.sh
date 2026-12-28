#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
export LC_ALL=C
deny='libav(codec|util|format|device|filter|resample)|libsw(scale|resample)|libpostproc|ffmpeg|vulkan|libanv|libvk|libspv|MoltenVK|NVMTLDriver|Metal|LLVM|GPUCompiler|spir[-_]?v'
symbols='_MTL|_vk[A-Z]|_anv_|_av(codec|util|format|device|filter|io|resample|_)|_sw[rs]_|_spv|_MPS[A-Z]|_postproc_|_avpriv_'
case $1 in
    static)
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
        ;;
    dyld)
        cd "$2"
        for name in control media; do
            sed -nE 's|^dyld\[[0-9]+\]: <[^>]+> (/.*)$|\1|p' "$name.dyld" | sort -u >"$name.images"
            grep -Fxq /usr/lib/libSystem.B.dylib "$name.images"
            grep -Ei "$deny" "$name.images" >"$name.hits" || test $? = 1
        done
        comm -13 control.hits media.hits >additional.hits
        if [[ -s additional.hits ]]; then
            echo 'FAIL forbidden mappings beyond IOKit' >&2
            cat additional.hits >&2
            exit 2
        fi
        ;;
    *) exit 64 ;;
esac
