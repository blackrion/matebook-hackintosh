#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
cd "$(dirname "$0")/../.."
bash native-metal/scripts/verify_metal_fast.sh
bash native-metal/scripts/build_stage1_isa_cache.sh
bash native-metal/tests/test_dump_3layer.sh
