#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
umask 077
export PATH="/usr/bin:/bin:/usr/sbin:/sbin:$HOME/.local/bin" PYTHONDONTWRITEBYTECODE=1
cd "$(dirname "$0")/../.."
exec /usr/bin/python3 -B -Werror -u native-platform/scripts/verify_native_all.py
