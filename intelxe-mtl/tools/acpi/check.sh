#!/bin/sh
# SPDX-License-Identifier: MIT
# Offline check of the ACPI tables in efi/ with Intel's ACPICA tools (iasl, acpiexec):
# every .dsl is compiled (iasl -ve) and the resulting AML is loaded into acpiexec, which
# runs namespace init and the _INI/_STA methods, with no hardware and no sudo. Nothing is
# written into the repository (build output goes to a temp dir).
#
#   tools/acpi/check.sh            compile + load every .dsl under efi/
#   tools/acpi/check.sh -v         also print acpiexec namespace/error detail
#
# Gating: iasl must compile with 0 Errors, and acpiexec must load the table without any
# ACPI Error other than AE_NOT_FOUND. AE_NOT_FOUND is expected here: acpiexec has no DSDT
# for this machine, so symbols a table references from the DSDT (\_SB.PC00.LPCB.EC0 ...)
# cannot resolve; the check prints how many there were. SSDT-ARCOFF resolves none because
# its _DSM is inside If (_OSI ("Darwin")), which is false under acpiexec.
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/../.." && pwd)
VERBOSE=0
[ "${1-}" = "-v" ] && VERBOSE=1
for t in iasl acpiexec; do
  command -v "$t" >/dev/null 2>&1 || { echo "$t not found: brew install acpica-tools" >&2; exit 127; }
done
TMP=""
cleanup() {
  if [ -n "$TMP" ] && [ -d "$TMP" ]; then
    rm -rf "$TMP"
  fi
}
trap cleanup EXIT INT TERM
TMP=$(mktemp -d "${TMPDIR:-/tmp}/xe-acpi.XXXXXX")
[ -n "$TMP" ] && [ -d "$TMP" ] || { echo "mktemp failed" >&2; exit 1; }
rc=0
n=0
for f in "$REPO"/efi/*.dsl "$REPO"/efi/sample-z790/acpi/*.dsl; do
  [ -f "$f" ] || continue
  n=$((n + 1))
  name=$(basename "$f" .dsl)
  d="$TMP/$n"
  mkdir -p "$d"
  iasl_log=$(iasl -ve -p "$d/$name" -I "$REPO/efi/sample-z790/acpi" "$f" 2>&1) || rc=1
  status=$(printf '%s\n' "$iasl_log" | grep -E 'Compilation (successful|failed)' | tail -1)
  errs=$(printf '%s\n' "$iasl_log" | grep -cE '^Error' || true)
  warns=$(printf '%s\n' "$iasl_log" | grep -cE '^Warning' || true)
  ex_log=$(cd "$d" && acpiexec -b 'quit' "$name.aml" 2>&1) || rc=1
  # expected: DSDT symbols absent in acpiexec
  missing=$(printf '%s\n' "$ex_log" | grep -c 'Could not resolve symbol' || true)
  # everything else from ACPICA's error channel (minus the exit-time cache tracker line)
  other=$(printf '%s\n' "$ex_log" | grep -E 'ACPI (Error|Exception)|Firmware Error' |
    grep -v 'Could not resolve symbol' | grep -v 'Object does not exist' |
    grep -v 'uttrack-902' | grep -v 'During name lookup/catalog' || true)
  objs=$(printf '%s\n' "$ex_log" | grep -m1 'Namespace contains' || true)
  case "$status" in *successful*) : ;; *) rc=1 ;; esac
  if [ -n "$other" ]; then rc=1; fi
  printf '%-16s %-42s errs=%s warns=%s unresolved=%s\n' "$name" "${status:-iasl: no result}" "$errs" "$warns" "$missing"
  if [ "$VERBOSE" = 1 ]; then
    printf '  %s\n' "$objs"
    printf '%s\n' "$ex_log" | grep -E 'Could not resolve symbol' | sort -u | head -4 | sed 's/^/  /'
    [ -n "$other" ] && printf '%s\n' "$other" | head -4 | sed 's/^/  ! /'
  fi
done
[ "$n" -gt 0 ] || { echo "no .dsl under efi/"; exit 1; }
exit $rc
