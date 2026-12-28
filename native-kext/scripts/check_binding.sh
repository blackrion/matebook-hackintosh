#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p build
for san in address,undefined thread none; do
    flags=(-arch x86_64 -std=c++17 -O2 -Wall -Wextra -Werror)
    if [[ $san != none ]]; then flags+=(-fsanitize="$san" -fno-sanitize-recover=all); fi
    xcrun clang++ "${flags[@]}" tests/binding.cpp -o "build/binding-$san"
    if [[ $san == none ]]; then
        leaks --atExit -- build/binding-none > build/binding-leaks.log 2>&1
        grep -F '0 leaks for 0 total leaked bytes.' build/binding-leaks.log
    else
        "build/binding-$san"
    fi
done
