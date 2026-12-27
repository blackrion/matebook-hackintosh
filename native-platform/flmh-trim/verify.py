# SPDX-License-Identifier: MIT
"""Inspect signed thin images. Require the matching 25G342 KDK."""
import os
from pathlib import Path
import plistlib
import re
import struct
import subprocess
import sys


def run(*args):
    return subprocess.check_output(args, text=True)


def require(ok, reason):
    if not ok:
        raise SystemExit(reason)


def kdk_check(root, imports, binary):
    system = root/"System/Library"
    version = plistlib.loads((system/"CoreServices/SystemVersion.plist").read_bytes())
    require(version["ProductBuildVersion"] == "25G342", "wrong KDK build")
    exported = set(run("nm", "-arch", "x86_64", "-gjU", system/"Kernels/kernel").split())
    allowed = set()
    providers = {}
    for kpi in ("BSDKernel", "IOKit", "Mach", "Libkern"):
        folder = system/"Extensions/System.kext/PlugIns"/(kpi+".kext")
        info = plistlib.loads((folder/"Info.plist").read_bytes())
        providers[info["CFBundleIdentifier"]] = info["CFBundleVersion"]
        allowed.update(run("nm", "-arch", "x86_64", "-ju", folder/kpi).split())
    declared = plistlib.loads((binary.parents[1]/"Info.plist").read_bytes())
    require(declared["OSBundleLibraries"] == providers, "KPI version mismatch")
    missing = imports - (exported & allowed)
    require(not missing, f"missing kernel/KPI symbols {sorted(missing)}")


def verify(binary, mode):
    header = struct.unpack_from("<4I", binary.read_bytes())
    require(header[:2] == (0xfeedfacf, 0x1000007) and header[3] == 11, "wrong Mach-O")
    symbols = run("nm", "-n", binary)
    imports = set(run("nm", "-ju", binary).split())
    require(imports and "pure_virtual" not in symbols, "empty imports or pure virtual")
    defined = {s: int(a, 16) for a, s in re.findall(r"^([0-9a-f]{16}) . (\S+)$", symbols, re.M)}
    cls = "18FLMHPlatformNative"
    require(mode in (0, 1) and ("__ZN"+cls+"13setPowerStateEmP9IOService" in defined)
            == bool(mode), "PM gate mismatch")
    begin = defined["__ZTV"+cls]+16
    end = defined["__ZTVN"+cls+"9MetaClassE"]-8  # trailing alignment
    slots = set(range(begin, end, 8))
    reloc = {int(a, 16) for a in re.findall(
        r"^([0-9a-f]+) False .*? UNSIGND False", run("otool", "-rv", binary), re.M)}
    require(slots and slots <= reloc and end not in reloc, "missing vtable relocation")
    require(len(slots) == 266 and len(imports) == 288 + mode, "unexpected ABI counts")
    kit = os.environ.get("FLMH_OFFLINE_KDK", "/Library/Developer/KDKs/KDK_26.7.3_25G342.kdk")
    kdk_check(Path(kit), imports, binary)
    print(f"START={mode} MH_KEXT_BUNDLE imports={len(imports)} slots={len(slots)} pure=0 "
          f"KDK=25G342 verified")


if __name__ == "__main__":
    verify(Path(sys.argv[1]), int(sys.argv[2]))
