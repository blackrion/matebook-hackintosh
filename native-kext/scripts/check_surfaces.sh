# SPDX-License-Identifier: MIT
# Sourced from verify_abi_and_build.sh.
for san in address,undefined thread; do
    xcrun clang++ "${flags[@]}" -std=c++17 -fsanitize="$san" -fno-sanitize-recover=all \
        tests/surfaces.cpp XeGraphics/core/Clients.cpp -o "build/surfaces-$san"
    "build/surfaces-$san"
done
xcrun clang++ "${flags[@]}" -std=c++17 tests/surfaces.cpp XeGraphics/core/Clients.cpp -o build/surfaces-leaks
leaks --atExit -- build/surfaces-leaks > build/surfaces-leaks.log 2>&1 || { cat build/surfaces-leaks.log; exit 1; }
grep -F '0 leaks for 0 total leaked bytes.' build/surfaces-leaks.log
