#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
cd "$(dirname "$0")/../.."
export PYTHONDONTWRITEBYTECODE=1
mode=${1:---offline}
case "$mode" in
    --offline|--live) ;;
    *) exit 64 ;;
esac
(( $# <= 1 )) || exit 64
native-media/scripts/stage_usb_media.sh
if [[ $mode == --offline ]]; then
    exec native-media/scripts/build_stage2_media.sh --offline
fi
native-media/scripts/build_stage2_avd.sh
# Propagate the strict audit status, including additional forbidden mappings.
exec native-media/scripts/build_stage2_media.sh
