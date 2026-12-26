#!/bin/bash
# SPDX-License-Identifier: MIT
# Only newly launched probes get ANV overrides. Never change the login session.
# NVMTL_ICD_LIB passes a root-ownership check in a release plugin. The VT
# decoder ignores INTELXE_ANV. Both therefore need a private dyld search path
# and evidence of the image that actually loaded, even with VK_DRIVER_FILES.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd -P)
exec python3 -B "$here/anv_live.py" "$@"
