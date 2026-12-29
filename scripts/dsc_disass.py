#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Fast (<0.1s) native 25G342 x86_64 dyld_shared_cache disassembler & inspector.

Examples:
  python3 scripts/dsc_disass.py MTLIGAccelDevice initWithAcceleratorPort:
  python3 scripts/dsc_disass.py +MTLIGAccelDevice deviceWithAcceleratorPort:
  python3 scripts/dsc_disass.py Metal MTLAddDevice --bytes 160
  python3 scripts/dsc_disass.py --class '^MTLIGAccelDevice$' AppleIntelICLGraphicsMTLDriver
  python3 scripts/dsc_disass.py --proto '^MTLDeviceSPI$' Metal
"""
import argparse
import ctypes
import ctypes.util
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
DSC = Path("/System/Cryptexes/OS/System/Library/dyld/dyld_shared_cache_x86_64h")
CACHE = ROOT / ".devtools/cache/dsc-25G342"
DEFAULT_IMAGES = (
    "/System/Library/Frameworks/Metal.framework/Metal",
    "/System/Library/Frameworks/MetalPerformanceShaders.framework/MetalPerformanceShaders",
    "/System/Library/PrivateFrameworks/IOAccelerator.framework/IOAccelerator",
    "/System/Library/Extensions/AppleIntelICLGraphicsMTLDriver.bundle/Contents/MacOS/AppleIntelICLGraphicsMTLDriver",
)


class DlInfo(ctypes.Structure):
    _fields_ = [
        ("dli_fname", ctypes.c_char_p),
        ("dli_fbase", ctypes.c_uint64),
        ("dli_sname", ctypes.c_char_p),
        ("dli_saddr", ctypes.c_uint64),
    ]


def ensure_extracted(dylib_path: str) -> Path:
    CACHE.mkdir(parents=True, exist_ok=True)
    name = Path(dylib_path).name
    target = CACHE / name
    if not target.is_file():
        subprocess.run(["ipsw", "dyld", "extract", str(DSC), name, "--output", str(CACHE)], check=True)
    if not target.is_file():
        subprocess.run(["ipsw", "dyld", "extract", str(DSC), dylib_path, "--output", str(CACHE)], check=True)
    return target


def disassemble_at(dylib_path: str, unslid: int, size: int, label: str) -> None:
    macho = ensure_extracted(dylib_path)
    out = subprocess.check_output(
        [
            "xcrun",
            "llvm-objdump",
            "-d",
            "--no-show-raw-insn",
            f"--start-address={unslid:#x}",
            f"--stop-address={unslid + size:#x}",
            str(macho),
        ],
        text=True,
    )
    print(f"=== {label} ({dylib_path} @ {unslid:#x}) ===")
    for line in out.splitlines()[4:]:
        if line.strip():
            print(line)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("target", help="ObjC class (prefix '+' for class method) or image name/path")
    ap.add_argument("symbol", nargs="?", help="ObjC selector or C symbol name")
    ap.add_argument("--class", dest="cls_re", help="Run ipsw class-dump --class <regex> on target dylib")
    ap.add_argument("--proto", dest="proto_re", help="Run ipsw class-dump --proto <regex> on target dylib")
    ap.add_argument("--image", action="append", default=[], help="Extra framework/bundle path to dlopen")
    ap.add_argument("--bytes", type=int, default=128, help="Number of bytes to disassemble (default: 128)")
    args = ap.parse_args()

    if args.cls_re:
        return subprocess.call(["ipsw", "class-dump", str(DSC), args.target, "--class", args.cls_re])
    if args.proto_re:
        return subprocess.call(["ipsw", "class-dump", str(DSC), args.target, "--proto", args.proto_re])
    if not args.symbol:
        ap.error("symbol/selector is required unless --class or --proto is used")

    objc = ctypes.CDLL(ctypes.util.find_library("objc"))
    dyld = ctypes.CDLL(None)
    handles = []
    for img in (*DEFAULT_IMAGES, *args.image):
        try:
            handles.append(ctypes.CDLL(img))
        except OSError:
            pass
    if args.target.startswith("/"):
        handles.append(ctypes.CDLL(args.target))

    dyld.dladdr.argtypes = [ctypes.c_uint64, ctypes.POINTER(DlInfo)]
    dyld.dladdr.restype = ctypes.c_int
    dyld._dyld_image_count.restype = ctypes.c_uint32
    dyld._dyld_get_image_header.argtypes = [ctypes.c_uint32]
    dyld._dyld_get_image_header.restype = ctypes.c_uint64
    dyld._dyld_get_image_vmaddr_slide.argtypes = [ctypes.c_uint32]
    dyld._dyld_get_image_vmaddr_slide.restype = ctypes.c_int64

    objc.objc_getClass.argtypes = [ctypes.c_char_p]
    objc.objc_getClass.restype = ctypes.c_void_p
    objc.sel_registerName.argtypes = [ctypes.c_char_p]
    objc.sel_registerName.restype = ctypes.c_void_p
    objc.class_getInstanceMethod.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
    objc.class_getInstanceMethod.restype = ctypes.c_void_p
    objc.class_getClassMethod.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
    objc.class_getClassMethod.restype = ctypes.c_void_p
    objc.method_getImplementation.argtypes = [ctypes.c_void_p]
    objc.method_getImplementation.restype = ctypes.c_uint64

    is_class_method = args.target.startswith("+")
    cls_name = args.target.lstrip("+-")
    cls = objc.objc_getClass(cls_name.encode())
    addr = 0
    label = ""
    if cls:
        sel = objc.sel_registerName(args.symbol.encode())
        m = objc.class_getClassMethod(cls, sel) if is_class_method else objc.class_getInstanceMethod(cls, sel)
        if not m:
            sys.exit(f"Selector not found: {'+' if is_class_method else '-'}[{cls_name} {args.symbol}]")
        addr = objc.method_getImplementation(m)
        label = f"{'+' if is_class_method else '-'}[{cls_name} {args.symbol}]"
    else:
        dyld.dlsym.argtypes = [ctypes.c_void_p, ctypes.c_char_p]
        dyld.dlsym.restype = ctypes.c_uint64
        sym = args.symbol.lstrip("_")
        addr = dyld.dlsym(ctypes.c_void_p(-2), sym.encode())
        if not addr:
            sys.exit(f"Neither ObjC class '{cls_name}' nor C symbol '{sym}' found in loaded images")
        label = sym

    slides = {
        dyld._dyld_get_image_header(i): dyld._dyld_get_image_vmaddr_slide(i)
        for i in range(dyld._dyld_image_count())
    }
    info = DlInfo()
    if not dyld.dladdr(addr, ctypes.byref(info)) or info.dli_fbase not in slides:
        sys.exit(f"Failed to resolve Mach-O image for address {addr:#x}")
    unslid = addr - slides[info.dli_fbase]
    disassemble_at(info.dli_fname.decode(), unslid, args.bytes, label)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
