# SPDX-License-Identifier: MIT
# Sourced at the workspace root by offline field comparisons only.
if [[ -z ${MESA_SRC:-} ]]; then
    MESA_SRC=$(python3 -B -c 'from scripts.gen_native_cdb import mesa; print(mesa()[0])')
fi
if [[ -z ${INTEL_MEDIA_SRC:-} && -d .devtools/prebuilt/media-driver-8d86c52 ]]; then
    INTEL_MEDIA_SRC=$PWD/.devtools/prebuilt/media-driver-8d86c52
fi
if [[ -n ${INTEL_MEDIA_SRC:-} && -z ${INTEL_GMM_SRC:-} && -d .devtools/prebuilt/gmmlib-9bb7b2c ]]; then
    INTEL_GMM_SRC=$PWD/.devtools/prebuilt/gmmlib-9bb7b2c
fi
