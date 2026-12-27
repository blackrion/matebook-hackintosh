# SPDX-License-Identifier: MIT
"""Offline, x86_64 only. Run via scripts/verify_abi_and_build.sh."""
from pathlib import Path
import plistlib
import re
import struct
import subprocess
import sys


def run(*args):
    return subprocess.check_output(args, text=True)


def require(ok, detail):
    if not ok:
        raise SystemExit(f"ABI mismatch: {detail}")


def tag(name):
    return str(len(name)) + name


def meta(name):
    return f"__ZN{tag(name)}10gMetaClassE"


class Image:
    def __init__(self, path):
        self.path = path
        self.data = path.read_bytes()
        self.symbols = {}
        self.by_addr = {}
        for line in run("nm", "-n", path).splitlines():
            fields = line.split()
            if len(fields) == 3 and re.fullmatch("[0-9a-f]{16}", fields[0]):
                addr = int(fields[0], 16)
                self.symbols[fields[2]] = addr
                self.by_addr[addr] = fields[2]
        self.external = {}
        for line in run("otool", "-rv", path).splitlines():
            if "UNSIGND" in line and line.split()[-1].startswith("_"):
                self.external[int(line.split()[0], 16)] = line.split()[-1]
        self.asm = run("otool", "-tvV", path)
        # All inspected kext bundles have identity-mapped __DATA.
        data = run("otool", "-l", path).split("segname __DATA\n", 1)[1]
        vm = int(re.search(r"vmaddr (\S+)", data)[1], 0)
        off = int(re.search(r"fileoff (\d+)", data)[1])
        require(vm == off, path)

    def pointer(self, addr):
        if addr in self.external:
            return self.external[addr]
        value, = struct.unpack_from("<Q", self.data, addr)
        return self.by_addr[value] if value else "0"

    def slot(self, name, offset):
        return self.pointer(self.symbols["__ZTV" + tag(name)] + 16 + offset)

    def check(self, name, parent, size, site=None, ctor=1):
        key = tag(name)
        addr = self.symbols[f"__ZN{key}10superClassE"]
        require(self.pointer(addr) == meta(parent), name + " superclass")
        body = self.asm.split(f"__ZN{key}9MetaClassC{ctor}Ev:", 1)[1].split("callq", 1)
        match = re.search(r"([0-9a-f]+)\s+movl\s+\$(0x[0-9a-f]+), %ecx[^\n]*\n[0-9a-f]+\s+$", body[0])
        require(match and int(match[2], 16) == size and
                "__ZN11OSMetaClassC2EPKcPKS_j" in body[1].splitlines()[0], name + " classSize")
        require(site is None or int(match[1], 16) == site, name + " constructor address")
        print(f"{name}: gMetaClass={self.symbols[meta(name)]:#x} size={size:#x} @ {match[1]}")

    def expect(self, name, offset, method):
        actual = self.slot(name, offset)
        require(actual == f"__ZN{tag(name)}{method}", f"{name}+{offset:#x}: {actual}")


def exports(path):
    return {line.split()[-1] for line in run("nm", "-gjU", path).splitlines() if line}


def inherited_target(image, parent, offset):
    symbol = image.slot(parent, offset)
    # Local inline implementations have no external linkage. Keep the
    # corresponding slots abstract until their signatures are established.
    if symbol in {"__ZN22IOGraphicsAccelerator212tmpTotalVRAMEv",
                  "__ZN22IOGraphicsAccelerator218totalTextureMemoryEv"}:
        return "___cxa_pure_virtual"
    return symbol


def inherit(image, parent, child, asm, length):
    # Preserve compiler-emitted local overrides. Materialize inherited pointers,
    # including pure slots, without inventing callable signatures for them.
    label = "__ZTV" + tag(child) + ":\n"
    before, rest = asm.split(label)
    table = re.match(r"(?:\s*\.quad\s+\S+\n)+", rest)[0]
    entries = table.split()
    values = entries[1::2]
    require(values[-1] == "0" and values[:2] == ["0", "0"] and len(values[2:]) == 0x858 // 8, child + " SDK prefix")
    base = image.symbols["__ZTV" + tag(parent)] + 16
    require(image.symbols[f"__ZTVN{tag(parent)}9MetaClassE"] == base + length, parent + " extent")
    slots = []
    for offset in range(0, length, 8):
        index = 2 + offset // 8
        local = values[index] if index < len(values) else ""
        slots.append(local if tag(child) in local else inherited_target(image, parent, offset))
    return before + label + "".join("\t.quad\t" + x + "\n" for x in ["0", "0"] + slots) + rest[len(table):]


def main():
    kdk = Path(sys.argv[1])
    require(run("plutil", "-extract", "ProductBuildVersion", "raw",
                kdk / "System/Library/CoreServices/SystemVersion.plist").strip() == "25G342", kdk)
    ext = kdk / "System/Library/Extensions"
    build = Path("build")
    gfx = build / "IOGraphicsFamily.x86_64"
    run("lipo", ext / "IOGraphicsFamily.kext/IOGraphicsFamily", "-thin", "x86_64", "-output", gfx)

    def kext(name, root=ext):
        return Image(root / (name + ".kext") / "Contents/MacOS" / name)

    graphics = Image(gfx)
    family = kext("IOAcceleratorFamily2")
    control = kext("AppleGraphicsDeviceControl", ext / "AppleGraphicsControl.kext/Contents/PlugIns")
    icl = kext("AppleIntelICLGraphics")
    fb = kext("AppleIntelICLLPGraphicsFramebuffer")
    acc, agdc = "IOGraphicsAccelerator2", "AppleGraphicsDeviceControl"
    graphics.check("IOAccelerator", "IOService", 0x88, 0x24c3f, 2)
    graphics.check("IOFramebuffer", "IOGraphicsDevice", 0x1d0, 0xbe55)
    family.check(acc, "IOAccelerator", 0xdd8, 0x3a283)
    control.check(agdc, "IOService", 0x110, 0xe0f)
    icl.check("IntelAccelerator", acc, 0x3740, 0x1f543)
    fb.check("AppleIntelFramebuffer", "IOFramebuffer", 0x9338, 0x211ce)
    fb.check("IntelFBClientControl", agdc, 0x110, 0xa59fe)
    for image, name in [(family, acc), (control, agdc), (graphics, "IOFramebuffer"),
                        (icl, "IntelAccelerator"), (fb, "AppleIntelFramebuffer")]:
        image.expect(name, 0x5c0, "5startEP9IOService")
        image.expect(name, 0x5c8, "4stopEP9IOService")
    for offset, method in [(0xa10, "19newSharedUserClientEv"), (0xa18, "9newDeviceEv"),
                           (0xae0, "15newCommandQueueEv")]:
        family.expect(acc, offset, method)
        icl.expect("IntelAccelerator", offset, method)
    fb.expect("IntelFBClientControl", 0x850,
              "24vendor_doDeviceAttributeEjPmmS0_S0_P25IOExternalMethodArguments")
    require(control.slot(agdc, 0x850) == "___cxa_pure_virtual", "AGDC abstract slot")
    fb.expect("AppleIntelFramebuffer", 0x9c8, "19getDisplayModeCountEv")
    client = "13newUserClientEP4taskPvjPP12IOUserClient"
    family.expect(acc, 0x778, client)
    allowed = set()
    for path in [kdk / "System/Library/Kernels/kernel", gfx, family.path, control.path]:
        allowed.update(exports(path))
    for name, parent, child, source, length in [
            ("XeGraphics", acc, "XeGraphics", family, 0xaf8),
            ("XeFramebuffer", agdc, "XeFBClientControl", control, 0x8a8)]:
        asm = inherit(source, parent, child, (build / (name + ".s")).read_text(), length)
        output = build / (name + ".inherited.s")
        output.write_text(asm)
        bundle = build / (name + ".kext/Contents")
        binary = bundle / "MacOS" / name
        binary.parent.mkdir(parents=True, exist_ok=True)
        info = (Path(name) / "Info.plist").read_bytes()
        personalities = plistlib.loads(info)["IOKitPersonalities"]
        match = personalities[name]
        require(len(personalities) == 1 and match["IOClass"] == name and
                match["IOProviderClass"] == "IOPCIDevice" and
                match["IOPCIPrimaryMatch"] == "0x7d558086", name + " PCI match")
        if name == "XeGraphics":
            require(match["IOMatchCategory"] == "IOAccelerator" and
                    match["MetalPluginName"] == "XeMTLDriver", "Metal matching")
        (bundle / "Info.plist").write_bytes(info)
        run("xcrun", "clang", "-arch", "x86_64", "-nostdlib", "-Wl,-kext", output, "-o", binary)
        result = Image(binary)
        undefined = set(run("nm", "-ju", binary).split())
        require(undefined and not undefined - allowed, sorted(undefined - allowed))
        print(f"{name}: {len(undefined)} imports resolved")
        for cls, base, size in ([(child, parent, 0xdd8)] if name == "XeGraphics" else
                               [(child, parent, 0x110), (name, "IOFramebuffer", 0x1d0)]):
            result.check(cls, base, size)
            result.expect(cls, 0x5c0, "5startEP9IOService")
            result.expect(cls, 0x5c8, "4stopEP9IOService")
        if name == "XeGraphics":
            result.expect(name, 0x778, client)
        tables = [(source, parent, child, length)]
        if name == "XeFramebuffer":
            tables.append((graphics, "IOFramebuffer", name, 0xaf8))
        for image, base, cls, extent in tables:
            overrides = {0, 8, 0x38, 0x5c0, 0x5c8}
            if cls == "XeGraphics":
                overrides.update((0x688, 0x778))
            elif cls == "XeFramebuffer":
                overrides.update((0x9a8, *range(0x9c0, 0x9f8, 8)))
            for offset in range(0, extent, 8):
                actual = result.slot(cls, offset)
                if offset in overrides:
                    require(tag(cls) in actual, f"{cls}+{offset:#x}: missing override")
                else:
                    require(actual == inherited_target(image, base, offset),
                            f"{cls}+{offset:#x}: {actual}")
                require((actual == "0") == (offset == extent - 8), f"{cls} terminator")
            print(f"{cls}: {extent // 8 - 1} slots and terminator verified")


if __name__ == "__main__":
    main()
