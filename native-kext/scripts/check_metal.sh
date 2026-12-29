# SPDX-License-Identifier: MIT
# Sourced by both gates with bin pointing at the checked executable.
deps=$(otool -L "$bin")
echo "$deps"
while read -r path rest; do
    case "$path" in
        /usr/lib/libc++.1.dylib|/usr/lib/libz.1.dylib|/usr/lib/libobjc.A.dylib|/usr/lib/libSystem.B.dylib) ;;
        /System/Library/Frameworks/Metal.framework/Versions/A/Metal|\
        /System/Library/Frameworks/Foundation.framework/Versions/C/Foundation|\
        /System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation|\
        /System/Library/Frameworks/IOSurface.framework/Versions/A/IOSurface|\
        /System/Library/Frameworks/IOKit.framework/Versions/A/IOKit) ;;
        *) echo "Unexpected dependency $path" >&2; exit 1 ;;
    esac
done < <(tail -n +2 <<< "$deps")
nm "$bin" > build/bundle.symbols
if grep -Ei ' (_+anv_|_+vk[A-Z]|_+spirv_|_+LLVM[A-Z]|_+nvmtl|_+nmx|_+nvrm)' build/bundle.symbols; then exit 1; fi
if [[ "$bin" == "$PWD/build/prototype/XeMTLDriver.bundle/Contents/MacOS/XeMTLDriver" ]]; then
    required=(xeNativeAccel xeNativeRun nm_link nm_encode xeEncodeInline xeEncodeBatch xeEncodeSubmit xeEncodeSegment xeTransaction xeExchange xeHandshake nm_compile_air_to_intel_cs nm_compile_render xeHDR xeQuartz xeMSAA xeGlass nm_isa_get_specialized brw_compile_cs brw_compile_vs brw_compile_fs)
    grep -F ' S _OBJC_CLASS_$_XeMTLBlitCommandEncoder' build/bundle.symbols
else
    required=(nm_link_relocatable nm_rebase_dispatch nm_encode nm_compile_air_to_intel_cs nm_compile_render_options brw_compile_cs brw_compile_vs brw_compile_fs)
    if grep -E 'XePrototypeDevice|XeBinaryArchive|_xe(NativeRun|Transaction|Exchange|Handshake|HDR|Quartz|MSAA|Glass)$' build/bundle.symbols; then
        echo 'Prototype code linked into live Metal bundle' >&2; exit 1
    fi
    for type in Buffer Texture CommandBuffer CommandQueue BlitEncoder ComputeEncoder RenderEncoder; do
        grep -Fq " S _OBJC_CLASS_\$_XeMTLNative$type" build/bundle.symbols
    done
fi
for entry in "${required[@]}"; do
    grep -Eq " [tT] _${entry}$" build/bundle.symbols
done
symbols=$(nm -g "$bin")
grep -F ' S _OBJC_CLASS_$_XeMTLDevice' <<< "$symbols"
grep -F ' U _OBJC_CLASS_$_MTLIOAccelDevice' <<< "$symbols"
