#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
export NM_GENERIC_V2=1
exec bash "$(dirname "$0")/build_stage1_generic_encoder.sh" "$@"
