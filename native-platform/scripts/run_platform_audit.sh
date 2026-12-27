#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
umask 077
cd "$(dirname "$0")/../.."
base=/tmp/native-platform-audit
if [[ ! -d "$base" ]]; then mkdir -m 700 "$base"; fi
[[ -O "$base" && ! -L "$base" && $(stat -f %Lp "$base") == 700 ]] || {
    echo "Expected private, owned directory $base" >&2
    exit 1
}
out=$(mktemp -d "$base/run.XXXXXXXX")
echo "$out"
export PYTHONDONTWRITEBYTECODE=1 TMPDIR="$out" CLANG_MODULE_CACHE_PATH="$out/modules"
./hacktion counters | tee "$out/counters.txt"
python3 -B -Werror -m unittest matebook14-native/tests/test_references.py matebook14-native/tests/test_asset_hygiene.py
python3 -B -Werror -m unittest discover -s native-platform -p 'test_*.py'
python3 -B -Werror native-platform/power/power_audit.py > "$out/power.json"
python3 -B -Werror native-platform/peripherals/hw_inventory.py > "$out/hardware.json"
python3 -B -Werror native-platform/scripts/ledger.py > "$out/ledger.json"
echo "PASS $out"
