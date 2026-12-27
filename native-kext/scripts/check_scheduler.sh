# SPDX-License-Identifier: MIT
for san in address,undefined thread; do
    xcrun clang++ "${flags[@]}" -std=c++17 -fsanitize="$san" -fno-sanitize-recover=all \
        tests/scheduler.cpp XeGraphics/core/Scheduler.cpp -o "build/scheduler-$san"
    "build/scheduler-$san"
done
xcrun clang++ "${flags[@]}" -std=c++17 tests/scheduler.cpp XeGraphics/core/Scheduler.cpp -o build/scheduler-leaks
leaks --atExit -- build/scheduler-leaks > build/scheduler.log 2>&1 || { cat build/scheduler.log; exit 1; }
grep -F '0 leaks for 0 total leaked bytes.' build/scheduler.log
