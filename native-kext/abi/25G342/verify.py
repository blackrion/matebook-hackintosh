# SPDX-License-Identifier: MIT
"""Offline, x86_64 only. Run via scripts/verify_abi_and_build.sh."""
from pathlib import Path
import plistlib
import re
import struct
import subprocess
import sys
from slots import ACCEL, CONTROL, QUEUE, RESOURCE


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
        # otool -V sometimes symbolizes a size immediate that happens to
        # equal a local function address. Decode the actual movl operand.
        self.asm = re.sub(r"(?m)^([0-9a-f]+)\s+movl\s+\$__[^,]+, %(ecx|edi)[^\n]*",
                          self.immediate, self.asm)
        # All inspected kext bundles have identity-mapped __DATA.
        data = run("otool", "-l", path).split("segname __DATA\n", 1)[1]
        vm = int(re.search(r"vmaddr (\S+)", data)[1], 0)
        off = int(re.search(r"fileoff (\d+)", data)[1])
        require(vm == off, path)

    def immediate(self, m):
        addr = int(m[1], 16)
        if self.data[addr] != {"ecx": 0xb9, "edi": 0xbf}[m[2]]:
            return m[0]
        value, = struct.unpack_from("<I", self.data, addr + 1)
        return f"{m[1]} movl ${value:#x}, %{m[2]}"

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


def adapters(image, reference, child, entries):
    result = {}
    for offset, (address, suffix) in entries.items():
        target = image.slot(reference, offset)
        owner = "IOGraphicsAccelerator2" if offset == 0x860 else reference
        prefix = "__ZNK" if entries is QUEUE and offset <= 0x970 else "__ZN"
        require(target == prefix + tag(owner) + suffix and image.symbols[target] == address,
                f"{reference}+{offset:#x}: {target} @ {address:#x}")
        result[offset] = prefix + tag(child) + suffix
    return result


def inherit(image, parent, child, asm, length, replacements):
    # Only SDK overrides and pinned private adapters may replace KDK slots.
    label = "__ZTV" + tag(child) + ":\n"
    before, rest = asm.split(label)
    table = re.match(r"(?:\s*\.quad\s+\S+\n)+", rest)[0]
    entries = table.split()
    values = entries[1::2]
    require(values[-1] == "0" and values[:2] == ["0", "0"] and len(values[2:]) == (0x120 if child == "XeAccelResource" else 0x968 if child.startswith("XeAccel") else 0x858) // 8, child + " SDK prefix")
    base = image.symbols["__ZTV" + tag(parent)] + 16
    require(image.symbols[f"__ZTVN{tag(parent)}9MetaClassE"] == base + length, parent + " extent")
    slots = []
    for offset in range(0, length, 8):
        index = 2 + offset // 8
        local = values[index] if index < len(values) else ""
        target = replacements.get(offset, image.slot(parent, offset))
        slots.append(local if tag(child) in local else target)
    return before + label + "".join("\t.quad\t" + x + "\n" for x in ["0", "0"] + slots) + rest[len(table):]


def main():
    kdk = Path(sys.argv[1])
    require(run("plutil", "-extract", "ProductBuildVersion", "raw",
                kdk / "System/Library/CoreServices/SystemVersion.plist").strip() == "25G342", kdk)
    ext = kdk / "System/Library/Extensions"
    build = Path(sys.argv[2]) if len(sys.argv) > 2 else Path("build")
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
    family.check("IOAccelDevice2", "IOUserClient", 0x188, 0xca35)
    family.check("IOAccelSharedUserClient2", "IOUserClient", 0x168, 0x2aea1)
    family.check("IOAccelSubmitter2", "IOUserClient", 0x568, 0x183a7, 2)
    family.check("IOAccelCommandQueue", "IOAccelSubmitter2", 0x6a8, 0x44377)
    family.check("IOAccelResource2", "OSObject", 0x180, 0x2108f, 2)
    family.check("IOAccelDisplayPipe", "IOService", 0x318, 0x491a3)
    resource = "IOAccelResource2"
    require({o for o in range(0, 0x280, 8) if family.slot(resource, o) == "___cxa_pure_virtual"}
            == set(RESOURCE), "resource pure slots")
    family.expect(resource, 0x120, "11allocMemoryEP14IOAccelShared2")
    family.expect(resource, 0x140, "10initializeEP22IOAccelNewResourceArgsy")
    family.expect(resource, 0x170, "7prepareEv")
    import ctypes
    lib = ctypes.CDLL("/System/Library/PrivateFrameworks/IOAccelerator.framework/IOAccelerator")
    code = ctypes.string_at(lib.IOAccelCommandQueueSubmitCommandBuffers, 140)
    for pattern in ("4d 63 66 04", "4b 8d 04 64 4c 8d 0c c5 08 00 00 00", "be 01 00 00 00"):
        require(bytes.fromhex(pattern) in code, "DSC QueueSubmit " + pattern)
    family.expect("IOAccelResource2", 0x1b0, "6pageonEP12IOAccelEventb")
    family.expect("IOAccelResource2", 0x1c0, "7pageoffEP12IOAccelEventbPb")
    family.expect("IOAccelDisplayPipe", 0x8e0, "25signalTransactionCompleteEP12IOAccelEvent")
    family.expect("IOAccelDisplayPipe", 0x980, "24framebuffer_did_power_onEv")
    family.expect("IOAccelDisplayPipe", 0x988, "22framebuffer_terminatedEv")
    for base in ("IOAccelDevice2", "IOAccelSharedUserClient2", "IOAccelCommandQueue"):
        family.expect(base, 0x850, "14externalMethodEjP25IOExternalMethodArgumentsP24IOExternalMethodDispatchP8OSObjectPv")
    for site, code in [(0x44210, "49 83 f9 08"), (0x44292, "45 8b 4f 04"),
                       (0x451a5, "41 8b 34 c6 41 8b 54 c6 04 49 8b 4c c6 08 4d 8b 44 c6 10"),
                       (0x45fe2, "41 8b 48 08"), (0x45ffd, "49 83 c0 10"),
                       (0x460e8, "45 8b 48 08 45 8b 68 0c"), (0x47165, "41 8b 4d 0c"),
                       (0x4d67a, "55 48 89 e5 5d c3"), (0x4785e, "48 8b 87 70 05 00 00"), (0x4786c, "48 8b 87 b0 05 00 00"),
                       (0x4787a, "8b 87 78 05 00 00"), (0x33aae, "49 6b ce 58"),
                       (0x45b50, "45 8b 4a 04"), (0x45847, "49 83 ff 07")]:
        require(family.data.startswith(bytes.fromhex(code), site), f"Family2 operand {site:#x}")
    pure = {o for o in range(0, 0xaf8, 8) if family.slot(acc, o) == "___cxa_pure_virtual"}
    require(pure == set(ACCEL) - {0x860, 0x868, 0xa10, 0xa18, 0xae0}, "17 pure accelerator slots")
    for offset, site in [(0x860, 0x434aa), (0x868, 0x434b6)]:
        require(family.symbols[family.slot(acc, offset)] == site, "local VRAM methods")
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
    # newUserClient: relative jump table at RIP(0x3e15b) + 0x561.
    table = 0x3e6bc
    for kind, entry, slot in [(5, 0x3e224, 0xa18), (6, 0x3e357, 0xa10), (8, 0x3e2fe, 0xae0)]:
        delta, = struct.unpack_from("<i", family.data, table + 4 * kind)
        require(table + delta == entry and
                family.data[entry:entry + 12] == bytes.fromhex("49 8b 07 4c 89 ff ff 90") + struct.pack("<I", slot),
                f"newUserClient type {kind} -> {slot:#x}")
    # Device/Shared legacy methods and Shared/Queue dispatch descriptors.
    for base, expected in ((0x6fbb0, (2, 0, 64)), (0x6fbe0, (2, 0, 64)),
                           (0x77cb0, (3, 0xffffffff, 0xffffffff)), (0x77ce0, (0, 1, 0)),
                           (0x77e00, (2, 1, 16)), (0x77e30, (0, 1, 0))):
        require(struct.unpack_from("<QQQ", family.data, base + 24) == expected, hex(base))
    for base, expected in ((0x780a0, (0, 0xffffffff, 0, 0xffffffff)),
                           (0x7c770, (0, 0, 0, 0)), (0x7c788, (0, 0xffffffff, 0, 0))):
        require(struct.unpack_from("<IIII", family.data, base + 8) == expected, hex(base))
    allowed = set()
    for path in [kdk / "System/Library/Kernels/kernel", gfx, family.path, control.path]:
        allowed.update(exports(path))
    private = {
        "XeAccelResource": adapters(icl, "IGAccelResource", "XeAccelResource", RESOURCE),
        "XeGraphics": adapters(icl, "IntelAccelerator", "XeGraphics", ACCEL),
        "XeFBClientControl": adapters(fb, "IntelFBClientControl", "XeFBClientControl", CONTROL),
        "XeAccelCommandQueue": adapters(family, "IOAccelCommandQueue", "XeAccelCommandQueue", QUEUE),
    }
    verified = 0
    # Six inherited methods are local text. Tail dispatch through the
    # exported base vtable preserves their ABI, including all argument regs.
    forward = {}
    for off in (0x18, 0x1b0, 0x1b8, 0x1c0, 0x1c8, 0x1d8):
        require(family.slot(resource, off) not in allowed, "local resource method")
        forward[off] = f"_xeResourceBase_{off:x}"
    private["XeAccelResource"].update(forward)
    for name, tables in {
        "XeGraphics": [
            (family, acc, "XeGraphics", 0xaf8, 0xf18),
            (family, resource, "XeAccelResource", 0x280, 0x180),
            (family, "IOAccelDevice2", "XeAccelDevice", 0x9b0, 0x188),
            (family, "IOAccelSharedUserClient2", "XeAccelSharedUserClient", 0x9a8, 0x178),
            (family, "IOAccelCommandQueue", "XeAccelCommandQueue", 0xa90, 0x6a8)],
        "XeFramebuffer": [
            (control, agdc, "XeFBClientControl", 0x8a8, 0x110),
            (graphics, "IOFramebuffer", "XeFramebuffer", 0xaf8, 0x228)],
    }.items():
        asm = (build / (name + ".s")).read_text()
        for source, parent, child, length, _ in tables:
            if child != "XeFramebuffer":
                asm = inherit(source, parent, child, asm, length, private.get(child, {}))
        if name == "XeGraphics":
            asm += "\n.text\n"
            for off, label in forward.items():
                asm += (f".globl {label}\n{label}:\n"
                        "movq __ZTV16IOAccelResource2@GOTPCREL(%rip), %rax\n"
                        f"jmpq *{off+16}(%rax)\n")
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
        objects = [build / src.with_suffix(".o").name for folder in ("core", "hw")
                   for src in sorted((Path(name) / folder).glob("*.cpp"))]
        if name == "XeFramebuffer":
            objects.append(build / "Bar0.o")
        run("xcrun", "clang", "-arch", "x86_64", "-nostdlib", "-Wl,-kext", output, *objects, "-o", binary)
        cores = (("Graphics", "AddressSpace", "PPGTT", "Session", "XeAccelCommandQueue", "GuCTransport", "Bar0", "Forcewake") if name == "XeGraphics"
                 else ("Transaction", "DisplayPipe", "DisplayPipeSync", "Panel"))
        defined = run("nm", "-gjU", binary)
        for core in cores:
            require("__ZN2xe" + tag(core) in defined, name + " missing " + core)
        result = Image(binary)
        if name == "XeGraphics":
            for off, label in forward.items():
                pc = result.symbols[label]
                disp, = struct.unpack_from("<i", result.data, pc + 3)
                jump = (bytes([0xff, 0x60, off+16]) if off+16 < 128 else
                        b"\xff\xa0" + struct.pack("<I", off+16))
                require(result.data[pc:pc+3] == bytes.fromhex("48 8b 05") and
                        result.pointer(pc+7+disp) == "__ZTV16IOAccelResource2" and
                        result.data.startswith(jump, pc+7), label + " base dispatch")
        undefined = set(run("nm", "-ju", binary).split())
        providers = allowed.copy()
        require(plistlib.loads(info)["OSBundleLibraries"]["com.apple.iokit.IOPCIFamily"] == "2.9",
                "PCI provider dependency")
        if name == "XeGraphics":
            providers.update(exports(ext / "IOSurface.kext/Contents/MacOS/IOSurface"))
        providers.update(exports(ext / "IOPCIFamily.kext/Contents/MacOS/IOPCIFamily"))
        require(undefined and not undefined - providers, sorted(undefined - providers))
        print(f"{name}: {len(undefined)} imports resolved")
        require(struct.unpack_from("<I", result.data, 12)[0] == 0xb, "MH_KEXT_BUNDLE")
        require("cxa_pure_virtual" not in run("nm", binary), name + " pure virtual")
        print(f"{name}: MH_KEXT_BUNDLE, zero pure virtual references")
        for image, base, cls, extent, size in tables:
            result.check(cls, base, size)
            if cls != "XeAccelResource":
                result.expect(cls, 0x5c0, "5startEP9IOService")
                start = result.asm.split(f"__ZN{tag(cls)}5startEP9IOService:", 1)[1].split("retq", 1)[0]
                if build == Path("build"):
                    require("xorl\t%eax, %eax" in start and "callq" not in start and "jmp" not in start,
                            cls + " default start guard")
                result.expect(cls, 0x5c8, "4stopEP9IOService")
            alloc = f"__ZNK{tag(cls)}9MetaClass5allocEv"
            require(result.pointer(result.symbols[f"__ZTVN{tag(cls)}9MetaClassE"] + 16 + 0x88) == alloc
                    and alloc in result.symbols, cls + " allocator")
            body = result.asm.split(alloc + ":", 1)[1].split("retq", 1)[0]
            require(f"${size:#x}, %edi" in body and "__ZN8OSObjectnwEm" in body and
                    f"__ZN{tag(base)}C2EPK11OSMetaClass" in body, cls + " concrete allocation")
            overrides = {
                0: "D1Ev", 8: "D0Ev", 0x38: "12getMetaClassEv",
                0x5c0: "5startEP9IOService", 0x5c8: "4stopEP9IOService",
            }
            if cls == "XeGraphics":
                overrides.update({0x688: "11getWorkLoopEv", 0x778: client})
            elif cls.startswith("XeAccel"):
                overrides[0x850] = "14externalMethodEjP25IOExternalMethodArgumentsP24IOExternalMethodDispatchP8OSObjectPv"
            elif cls == "XeFramebuffer":
                overrides.update({
                    0x9a8: "16getApertureRangeEi",
                    0x9c0: "15getPixelFormatsEv",
                    0x9c8: "19getDisplayModeCountEv",
                    0x9d0: "15getDisplayModesEPi",
                    0x9d8: "28getInformationForDisplayModeEiP24IODisplayModeInformation",
                    0x9e0: "29getPixelFormatsForDisplayModeEii",
                    0x9e8: "19getPixelInformationEiiiP18IOPixelInformation",
                    0x9f0: "21getCurrentDisplayModeEPiS0_",
                })
            for offset in range(0, extent, 8):
                actual = result.slot(cls, offset)
                if offset in private.get(cls, {}):
                    require(actual == private[cls][offset] and actual in result.symbols,
                            f"{cls}+{offset:#x}: {actual}")
                elif offset in overrides:
                    prefix = "__ZNK" if offset in (0x38, 0x688) else "__ZN"
                    require(actual == prefix + tag(cls) + overrides[offset] and actual in result.symbols,
                            f"{cls}+{offset:#x}: {actual}")
                else:
                    require(actual == image.slot(base, offset),
                            f"{cls}+{offset:#x}: {actual}")
                require((actual == "0") == (offset == extent - 8), f"{cls} terminator")
            verified += extent // 8 - 1
            print(f"{cls}: {extent // 8 - 1} slots and terminator verified")
    require(verified == 2009, "combined slot count")
    print(f"{build}: {verified}/2009 slots verified")


if __name__ == "__main__":
    main()
