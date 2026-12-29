#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
cd "$(dirname "$0")/.."
bundle="$PWD/build/prototype/XeMTLDriver.bundle"
codesign --verify --strict "$bundle"
tmp=$(mktemp -d "$PWD/build/capture.XXXXXXXX")
trap 'rm -rf "$tmp"' EXIT
xcrun clang -arch x86_64 -Wall -Wextra -Werror -O2 -fobjc-arc tests/capture_metal.m \
    -framework Foundation -framework Metal -o "$tmp/probe"
trace="$tmp/frame.gputrace"
rc=0
MTL_CAPTURE_ENABLED=1 XE_ISA_CACHE_DIR="$tmp/cache" leaks --atExit -- \
    "$tmp/probe" "$bundle" "$trace" >"$tmp/log" 2>&1 || rc=$?
cat "$tmp/log"
grep -Fq '0 leaks for 0 total leaked bytes.' "$tmp/log"
(( rc == 0 ))
grep -Fxq 'Xe offline capture stopped' "$tmp/log"
test -d "$trace"
test -n "$(find "$trace" -type f -size +0c -print -quit)"
echo 'Xe offline GPU trace written'
