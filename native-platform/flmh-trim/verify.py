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


def kdk_check(root, imports, binary, mode=0):
    system = root/"System/Library"
    version = plistlib.loads((system/"CoreServices/SystemVersion.plist").read_bytes())
    require(version["ProductBuildVersion"] == "25G342", "wrong KDK build")
    exported = set(run("nm", "-arch", "x86_64", "-gjU", system/"Kernels/kernel").split())
    allowed = set()
    providers = {}
    for kpi in ("BSDKernel", "IOKit", "Mach", "Libkern") + (("Unsupported",) if mode else ()):
        folder = system/"Extensions/System.kext/PlugIns"/(kpi+".kext")
        info = plistlib.loads((folder/"Info.plist").read_bytes())
        providers[info["CFBundleIdentifier"]] = info["CFBundleVersion"]
        allowed.update(run("nm", "-arch", "x86_64", "-ju", folder/kpi).split())
    resolved = exported & allowed
    if mode:
        acpi = system/"Extensions/IOACPIFamily.kext/Contents"
        info = plistlib.loads((acpi/"Info.plist").read_bytes())
        providers[info["CFBundleIdentifier"]] = info["CFBundleVersion"]
        resolved.update(run("nm", "-arch", "x86_64", "-gjU", acpi/"MacOS/IOACPIFamily").split())
        require("__ZN20IOACPIPlatformDevice9metaClassE" in imports, "missing ACPI backend")
    declared = plistlib.loads((binary.parents[1]/"Info.plist").read_bytes())
    require(declared["OSBundleLibraries"] == providers, "KPI version mismatch")
    missing = imports - resolved
    require(not missing, f"missing kernel/KPI symbols {sorted(missing)}")


def compare_slots(kernel, binary, cls, begin, defined):
    # Resolve kernel virtual addresses and the kext's external/local relocations separately.
    by_address = {}
    for addr, name in re.findall(r"^([0-9a-f]{16}) . (\S+)$", run("nm", "-n", kernel), re.M):
        by_address.setdefault(int(addr, 16), set()).add(name)
    base = next(addr for addr, names in by_address.items() if "__ZTV9IOService" in names)
    vm, fileoff = re.search(r"segname __DATA_CONST\s+vmaddr (\S+)\s+vmsize \S+\s+fileoff (\d+)",
                            run("otool", "-l", kernel)).groups()
    ptrs = struct.unpack_from("<266Q", kernel.read_bytes(), base - int(vm, 16) + int(fileoff) + 16)
    external = {int(a, 16): n for a, n in re.findall(
        r"^([0-9a-f]+) .*?True\s+UNSIGND\s+False\s+(\S+)$", run("otool", "-rv", binary), re.M)}
    image = binary.read_bytes()
    for index, ptr in enumerate(ptrs):
        addr = begin + index*8
        expected = by_address[ptr]
        if addr in external:
            require(external[addr] in expected, f"wrong inherited slot {index}")
            continue
        target, = struct.unpack_from("<Q", image, addr)
        overrides = {re.sub(r"^__ZN(K?)(9IOService|8OSObject|15IORegistryEntry)", r"__ZN\g<1>"+cls, n)
                     .replace("PS_", "P9IOService") for n in expected}
        require(target and any(defined.get(n) == target for n in overrides), f"wrong override slot {index}: {expected} {target}")


def check_module(binary, defined, reloc):
    sections = {(seg, name): (int(addr, 16), int(size, 16), int(offset))
                for name, seg, addr, size, offset in re.findall(
                    r"sectname (\S+)\s+segname (\S+)\s+addr (\S+)\s+size (\S+)\s+offset (\d+)",
                    run("otool", "-l", binary))}
    image = binary.read_bytes()
    text, length, code_offset = sections["__TEXT", "__text"]
    require(code_offset + length <= len(image), "truncated __text")
    _, size, offset = sections.get(("__DATA", "__mod_init_func"), (0, 0, 0))
    require(size >= 8 and size % 8 == 0 and offset + size <= len(image),
            "missing or invalid __DATA,__mod_init_func")
    data, size, offset = sections["__DATA", "__data"]
    info = defined.get("_kmod_info")
    # mach/kmod.h kmod_info_64_v1_t is packed to 4 bytes, including its pointer fields.
    require(info is not None and data <= info and info + 196 <= data + size, "invalid _kmod_info")
    for field, delta in (("kmodStart", 180), ("kmodStop", 188)):
        addr = info + delta
        target, = struct.unpack_from("<Q", image, offset + addr - data)
        require(target and text <= target < text + length and target == defined.get("_" + field)
                and addr in reloc, f"invalid _kmod_info entry {field}")

    plist = plistlib.loads((binary.parents[1]/"Info.plist").read_bytes())
    version = plist.get("CFBundleVersion")
    require(isinstance(version, str) and version, "invalid CFBundleVersion")
    for key, expected in (("CFBundleInfoDictionaryVersion", "6.0"),
                          ("CFBundleShortVersionString", version),
                          ("OSBundleCompatibleVersion", version), ("OSBundleRequired", "Root")):
        require(plist.get(key) == expected, f"invalid {key}")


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
    check_module(binary, defined, reloc)
    require(slots and slots <= reloc and end not in reloc, "missing vtable relocation")
    require(len(slots) == 266 and len(imports) == (288, 315)[mode], f"unexpected ABI counts {len(imports)} {len(slots)}")
    kit = os.environ.get("FLMH_OFFLINE_KDK", "/Library/Developer/KDKs/KDK_26.7.3_25G342.kdk")
    asm = run("otool", "-tvV", binary)
    require(not re.search(r"\b(?:wrmsr|rdmsr)\b", asm) and ("_rdmsr_carefully" in imports)==bool(mode), "MSR gate mismatch")
    if not mode:
        stub = asm.split("__ZN"+cls+"5startEP9IOService:\n")
        require(len(stub)==2 and [" ".join(row.split()[1:]) for row in stub[1].splitlines()[:5]]
                == ["pushq %rbp", "movq %rsp, %rbp", "xorl %eax, %eax", "popq %rbp", "retq"],
                "START=0 stub mismatch")
    kdk_check(Path(kit), imports, binary, mode)
    compare_slots(Path(kit)/"System/Library/Kernels/kernel", binary, cls, begin, defined)
    if mode:
        kc = "/System/Library/KernelCollections/BootKernelExtensions.kc"
        bundle = binary.parents[2].resolve()
        # --repository expects a directory and can return 0 without reading a KC file.
        # Use --boot-path to require actual symbol resolution from this collection.
        report = run("kmutil", "libraries", "--boot-path", kc, "--bundle-path", bundle, "--unsupported")
        resolved = set(re.findall(r"^\s*(\S+) in " + re.escape(kc) + ":", report, re.M))
        require(imports <= resolved, f"missing BootKC symbols {sorted(imports - resolved)}")
    print(f"START={mode} MH_KEXT_BUNDLE imports={len(imports)} slots={len(slots)} pure=0 "
          f"KDK=25G342 verified")


if __name__ == "__main__":
    verify(Path(sys.argv[1]), int(sys.argv[2]))
