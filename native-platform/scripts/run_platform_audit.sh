#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
umask 077
export PATH="/usr/bin:/bin:/usr/sbin:/sbin:$HOME/.local/bin"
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
audit_python() { python3 -B -Werror "$@"; }
audit_python native-platform/acceptance/collect_baseline.py --counters-only > "$out/counters.json"
audit_python -m unittest matebook14-native/tests/test_references.py matebook14-native/tests/test_asset_hygiene.py
audit_python -m unittest discover -s native-platform -p 'test_*.py'
audit_python native-platform/acpi/verify_minimal_set.py > "$out/minimal.json"
audit_python native-platform/usb_manifest/verify_stack_bundle.py > "$out/NATIVE_USB_READINESS.md"
audit_python native-platform/power/idle_window.py --run-dir "$out"
audit_python native-platform/power/power_audit.py > "$out/power.json"
audit_python native-platform/peripherals/hw_inventory.py > "$out/hardware.json"
source native-platform/scripts/native_build.sh
native_binary "$native_cc" -std=c11 -Wall -Wextra -Werror native-platform/audio/audio_bench.c \
    -framework CoreAudio -framework CoreFoundation -o "$out/audio_bench"
"$out/audio_bench" > "$out/audio_bench.json"
audit_python native-platform/io/io_probe.py > "$out/io.json"
audit_python native-platform/scripts/ledger.py > "$out/ledger.json"
audit_python native-platform/acpi/ssdt_audit.py > "$out/ssdt.json"
audit_python native-platform/acceptance/collect_baseline.py --audio-bench "$out/audio_bench.json" > "$out/baseline.json"
audit_python native-platform/acceptance/compare_baselines.py \
    "$out/baseline.json" "$out/baseline.json" > "$out/self-diff.json"
echo "PASS $out"
