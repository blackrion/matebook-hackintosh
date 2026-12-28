# SPDX-License-Identifier: MIT
joint=(tests/joint.cpp XeGraphics/{core,hw}/*.cpp XeFramebuffer/{core,hw}/*.cpp)
for san in address,undefined thread none; do
    opts=(-std=c++17 -DXE_ALLOW_LIVE_HW_START=1)
    if [[ $san != none ]]; then opts+=(-fsanitize="$san" -fno-sanitize-recover=all); fi
    xcrun clang++ "${flags[@]}" "${opts[@]}" "${joint[@]}" -o "build/joint-$san"
    if [[ $san == none ]]; then
        leaks --atExit -- build/joint-none ${XE_GUC_CSS:+"$XE_GUC_CSS"} > build/joint.log 2>&1 || { cat build/joint.log; exit 1; }
        grep -F '0 leaks for 0 total leaked bytes.' build/joint.log
    else
        "build/joint-$san" ${XE_GUC_CSS:+"$XE_GUC_CSS"}
    fi
done
