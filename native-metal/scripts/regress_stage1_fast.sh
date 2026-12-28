#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
cd "$(dirname "$0")/../.."
log=$(mktemp -d /tmp/native-metal-fast.XXXXXX)
echo "Logs in $log"
python3 native-metal/tests/check_counters.py --sample | tee "$log/before"
python3 native-metal/tests/check_counters.py "$log/before" "$log/before"
for name in oled_2880x1920 yuv_mps archive_ci_chain 3d_cube_argbuf fc_array_indirect msaa_glass bcs_stencil hdr_atomic vbuf_slm compute render textured skylight helper write_2d skylight_live \
            skylight_blur_live quartzcore_live coreimage_live mps_live isa_cache 3d_primitives generic_v2 generic_v3 generic_v4; do
    echo "Running $name"
    bash "native-metal/scripts/build_stage1_$name.sh" 2>&1 | tee "$log/$name.log"
done
(cd matebook14-native/tests && PYTHONDONTWRITEBYTECODE=1 python3 -m unittest test_references test_asset_hygiene)
python3 native-metal/tests/check_counters.py --sample | tee "$log/after"
python3 native-metal/tests/check_counters.py "$log/before" "$log/after"
