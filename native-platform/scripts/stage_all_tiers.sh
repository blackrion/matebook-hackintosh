#!/bin/bash
# SPDX-License-Identifier: MIT
# Rebuild offline review packages only. No volume discovery or installation.
set -euo pipefail
reuse=0
if [[ ${1-} == --assemble-only ]]; then reuse=1; shift; fi
if [[ $# != 2 || $1 != --tier || ! $2 =~ ^(1|2|3|all)$ ]]; then
    echo "usage: $0 [--assemble-only] --tier 1|2|3|all" >&2
    exit 2
fi
cd "$(dirname "$0")/../.."
umask 077
export PYTHONDONTWRITEBYTECODE=1 PYTHONWARNINGS=error
stage_pair() {
    if (( reuse )); then return; fi
    FLMH_STAGE_ALLOW_START=0 bash "$1"
    FLMH_STAGE_ALLOW_START=1 bash "$1"
}
assemble() {
    python3 -B -Werror "native-platform/usb_manifest/stage_tier${1}_usb.py"
}

stage_pair native-input/scripts/stage_usb_input.sh
if [[ $2 == 1 || $2 == all ]]; then assemble 1; fi
if [[ $2 != 1 ]]; then
    stage_pair native-platform/flmh-trim/build.sh
    if [[ $2 == 2 || $2 == all ]]; then assemble 2; fi
fi
if [[ $2 == 3 || $2 == all ]]; then
    echo 'Tier 3 未签收，仅供离线审查。' >&2
    if (( !reuse )); then
        XE_METAL_LIVE=0 bash native-kext/scripts/verify_abi_and_build.sh
        XE_STAGE_ALLOW_START=0 bash native-kext/scripts/stage_usb_package.sh
        XE_STAGE_ALLOW_START=1 bash native-kext/scripts/stage_usb_package.sh
        bash native-media/scripts/stage_usb_media.sh
    fi
    assemble 3
fi
