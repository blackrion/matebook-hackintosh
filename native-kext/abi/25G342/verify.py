# SPDX-License-Identifier: MIT
"""Offline, x86_64 only. Run via scripts/verify_abi_and_build.sh."""
from pathlib import Path
import plistlib
import re
import struct
import subprocess
import sys
from slots import EVENT, ACCEL, CONTROL, QUEUE, RESOURCE, RESOURCE_LIFE, PIPE, MACHINE, MEMORY_MAP


def run(*args):
    return subprocess.check_output(args, text=True)


def require(ok, detail):
    if not ok:
        raise SystemExit(f"ABI mismatch: {detail}")


def tag(name):
    return str(len(name)) + name


def meta(name):
    return f"__ZN{tag(name)}10gMetaClassE"


def check_cold_match(ext, name, match, driver):
    framebuffer = name == "XeFramebuffer"
    reference = "AppleIntelICLLPGraphicsFramebuffer" if framebuffer else "AppleIntelICLGraphics"
    plist = ext / (reference + ".kext/Contents/Info.plist")
    apple, = plistlib.loads(plist.read_bytes())["IOKitPersonalities"].values()
    for key in ("IOProviderClass", "IOPCIClassMatch", "IOMatchCategory", "IOProbeScore"):
        require(match.get(key) == apple[key], f"{name} {key} vs {reference}")
    if framebuffer:
        # XeTier3 boot 1: IONDRVFramebuffer matched GFX0 as "display".
        require(match["IOProbeScore"] > 20000, "must outrank IONDRVFramebuffer")
    else:
        require(match.get("MetalPluginClassName") == driver["NSPrincipalClass"] == "XeMTLDevice"
                and match["MetalPluginName"] == driver["CFBundleExecutable"] == "XeMTLDriver"
                and driver["CFBundlePackageType"] == "BNDL", "Metal plugin identity")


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
        self.commands = run("otool", "-l", path)
        data = self.commands.split("segname __DATA\n", 1)[1]
        vm = int(re.search(r"vmaddr (\S+)", data)[1], 0)
        off = int(re.search(r"fileoff (\d+)", data)[1])
        require(vm == off, path)

    def section(self, segment, name):
        match = re.search(rf"sectname {name}\s+segname {segment}\s+addr (\S+)\s+size (\S+)\s+offset (\d+)",
                          self.commands)
        require(match, f"{self.path}: missing {segment},{name}")
        addr, size, offset = (int(value, 0) for value in match.groups())
        require(offset == addr and size and offset + size <= len(self.data), f"{self.path}: invalid {segment},{name}")
        return addr, addr + size

    def check_module(self, info):
        text, end = self.section("__TEXT", "__text")
        data, limit = self.section("__DATA", "__data")
        module = self.symbols.get("_kmod_info", 0)
        # SDK mach/kmod.h packs kmod_info_64_v1_t on 4-byte boundaries.
        entries = module + 0xb4
        require(data <= module and entries + 16 <= limit, f"{self.path}: invalid _kmod_info")
        for index, field in enumerate(("start", "stop")):
            slot = entries + index * 8
            target, = struct.unpack_from("<Q", self.data, slot)
            symbol = "__ZL" + tag("kmod" + field.title()) + "P9kmod_infoPv"
            require(slot not in self.external and target and text <= target < end
                    and target == self.symbols.get(symbol),
                    f"{self.path}: _kmod_info.{field}={target:#x}, expected {symbol} in __TEXT,__text")
        init, finish = self.section("__DATA", "__mod_init_func")
        require((finish - init) % 8 == 0, f"{self.path}: malformed __mod_init_func")
        version = info["CFBundleVersion"]
        for key, expected in (("CFBundleInfoDictionaryVersion", "6.0"),
                              ("CFBundleShortVersionString", version),
                              ("OSBundleCompatibleVersion", version),
                              ("OSBundleRequired", None)):
            require(info.get(key) == expected, f"{self.path}: expected {key}={expected}")
        print(f"{self.path.name}: _kmod_info start/stop, __mod_init_func and plist verified")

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
        owner = "IOGraphicsAccelerator2" if entries is ACCEL and offset == 0x860 else reference
        prefix = "__ZNK" if entries is QUEUE and offset <= 0x970 else "__ZN"
        require(target == prefix + tag(owner) + suffix and image.symbols[target] == address,
                f"{reference}+{offset:#x}: {target} @ {address:#x}")
        result[offset] = prefix + tag(child) + suffix
    return result


OBJECTS = {"XeTask", "XeEventMachine", "XeAccelResource", "XeSysMemory", "XeMemoryMap"}


def inherit(image, parent, child, asm, length, replacements):
    # Only SDK overrides and pinned private adapters may replace KDK slots.
    label = "__ZTV" + tag(child) + ":\n"
    before, rest = asm.split(label)
    table = re.match(r"(?:\s*\.quad\s+\S+\n)+", rest)[0]
    entries = table.split()
    values = entries[1::2]
    require(values[-1] == "0" and values[:2] == ["0", "0"] and len(values[2:]) == (0x120 if child in OBJECTS else 0x968 if child.startswith("XeAccel") else 0x858) // 8, child + " SDK prefix")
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
    staged = Path(sys.argv[3]) if len(sys.argv) > 3 else None
    gfx = build / "IOGraphicsFamily.x86_64"
    run("lipo", ext / "IOGraphicsFamily.kext/IOGraphicsFamily", "-thin", "x86_64", "-output", gfx)

    def kext(name, root=ext):
        return Image(root / (name + ".kext") / "Contents/MacOS" / name)

    backlight = build / "AppleBacklight.x86_64"
    run("lipo", ext / "AppleBacklight.kext/Contents/MacOS/AppleBacklight",
        "-thin", "x86_64", "-output", backlight)
    image = backlight.read_bytes()
    for pc, offset in ((0x1409, 0xa60), (0x1d64, 0xa58)):
        require(image.startswith(bytes.fromhex("ba 74 6c 6b 62 ff 90") + struct.pack("<I", offset), pc),
                "AppleBacklight bklt dispatch")
    graphics = Image(gfx)
    graphics.expect("IOFramebuffer", 0xa58, "25setAttributeForConnectionEijm")
    graphics.expect("IOFramebuffer", 0xa60, "25getAttributeForConnectionEijPm")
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
    for offset, suffix in [(0x9f8, "14setDisplayModeEii"),
                           (0xad0, "24registerForInterruptTypeEjPFvP8OSObjectPvES1_S2_PS2_"),
                           (0xad8, "19unregisterInterruptEPv"), (0xae0, "17setInterruptStateEPvj")]:
        graphics.expect("IOFramebuffer", offset, suffix)
    require(fb.data.startswith(bytes.fromhex("41 83 fc 01"), 0xa6207) and
            0xa6c58 + struct.unpack_from("<i", fb.data, 0xa6c58)[0] == 0xa5fa8 and
            fb.data.startswith(bytes.fromhex("49 c7 45 00 dc 00 00 00"), 0xa6015) and
            fb.data.startswith(bytes.fromhex("49 c7 45 00 2c 00 00 00"), 0xa6731),
            "AGDC selectors and output lengths")
    for index, target in ((8, 0xa6a3d), (9, 0xa6896)):
        require(0xa6c58 + struct.unpack_from("<i", fb.data, 0xa6c58 + 4*index)[0] == target,
                "AGDC stream selector")
    for call, target in ((0xa6a33, 0x80970), (0xa6a8e, 0x80e8e), (0xa6bd7, 0x81026)):
        require(fb.data[call] == 0xe8 and call+5+struct.unpack_from("<i", fb.data, call+1)[0] == target,
                "AGDC stream method")
    require(fb.data.startswith(bytes.fromhex("e8 2d 9a fd ff"), 0xa67c6) and
            fb.data.startswith(bytes.fromhex("48 8b 48 0c"), 0x805d4) and
            fb.data.startswith(bytes.fromhex("48 89 4b 10"), 0x8066a) and
            fb.data.startswith(bytes.fromhex("c7 83 ac 00 00 00 01 00 00 00"), 0x806f5),
            "ICL GetLinkConfig timing and active state offsets")
    event, fast, task = "IOAccelEventMachine2", "IOAccelEventMachineFast2", "IOAccelTask"
    family.check(event, "OSObject", 0xf0, 0x11eb9)
    family.check(fast, event, 0xd30, 0x2ff2d)
    family.check(task, "OSObject", 0x258, 0x38c51)
    family.expect(acc, 0x8d0, "14createResourceEP14IOAccelShared2j")
    require(family.data.startswith(bytes.fromhex("31 f6 ba 40 00 00 00 ff 90 d0 08 00 00"), 0x494b3),
            "display pipe internal resource (null shared, type 0x40)")
    family.expect(acc, 0x728, "12requestProbeEj")
    family.expect(acc, 0x850, "18acceleratorDidLockEPKci")
    family.expect(acc, 0x858, "21acceleratorWillUnlockEPKci")
    # Machine 0x868/870 return bool. The same offsets on Pipe return void.
    # A name-only vtable check cannot distinguish these ABIs.
    for pc, op in [(0xe201, "ff 90 68 08 00 00 41 89 c6 84 c0"),
                   (0xe2f9, "ff 90 70 08 00 00 4d 8b be 28 01 00 00 84 c0 0f 84 a4 00 00 00"),
                   (0xe3b2, "41 f6 87 91 0c 00 00 20 0f 84 9b 00 00 00"),
                   (0xe45e, "e8 81 91 04 00"),
                   (0x4a727, "ff 90 d0 0a 00 00 85 c0"), (0x4a73a, "31 d2 ff 90 e0 0a 00 00"),
                   (0x4a59e, "ff 90 58 08 00 00 48 85 c0"), (0x4a60b, "ff 90 70 01 00 00 84 c0"),
                   (0x3bd33, "49 89 86 50 01 00 00"), (0x52240, "4c 89 ab 90 00 00 00"),
                   (0x52252, "4c 89 7b 18"), (0x52666, "4d 89 be 98 00 00 00"),
                   (0x524de, "ff 90 78 01 00 00"), (0x527fc, "ff 90 70 01 00 00")]:
        require(family.data.startswith(bytes.fromhex(op), pc), f"display ABI {pc:#x}")
    require(re.search(r"(?m)^0*5760f\s+callq\s+_panic", family.asm), "mode failure panic")
    # 25G342 M1: client resource layout, map owner, task pairing,
    # sparse segment slots, scheduled/completed cookies and event timeline.
    for pc, op in [
        (0x2b81d, "48 83 f9 68"),
        (0x2b837, "8b 8f e8 0c 00 00 48 83 c1 58"),
        (0x2b84d, "0f b6 46 20 83 f8 06 74 09 83 f8 01"),
        (0x21f50, "4c 89 a3 80 00 00 00"),
        (0x2206e, "48 89 83 c8 00 00 00"),
        (0x2c115, "e8 38 aa ff ff"),
        (0x26bba, "48 89 43 40"),
        (0x26bc9, "4c 89 73 70"),
        (0x21335, "89 81 00 01 00 00"),
        (0x2c312, "48 89 41 50 48 8d 71 10 48 8d 51 18"),
        (0x2a2c2, "49 89 04 24 49 8b"),
        (0x44cc4, "49 8b be 00 01 00 00 48 89 bb b8 05 00 00"),
        (0x33acc, "42 8d 04 f5 00 00 00 00 41 89 44 24 0c"),
        (0x33b44, "45 0f b7 6c 07 56"),
        (0x33bc2, "48 c7 04 c1 00 00 00"),
        (0x45301, "4c 89 65 d0 49 89 cc"),
        (0x45394, "4c 8d bb c8 05 00 00"),
        (0x453e6, "48 8b 55 d0 31 c9"),
        (0x45426, "ff 90 b8 01 00 00"),
        (0x4544b, "ff 90 b0 01 00 00"),
        (0x1d88d, "4d 89 b7 c8 00 00 00 49 89 9f d0 00 00 00"),
        (0x1d9a0, "b9 07 00 00 00"),
        (0x300e7, "46 89 bc 33 fc 00 00 00"),
        (0x301c3, "8b 84 c7 fc 00 00 00"),
        (0x31242, "48 8b 0c c2 39 ce"),
    ]:
        require(family.data.startswith(bytes.fromhex(op), pc), f"M1 Family2 {pc:#x}")
    require(icl.data.startswith(bytes.fromhex("4c 8d 9b c8 05 00 00"), 0x2b0cd), "ICL queue event")
    # Pin both sides of the synchronous registration. A correct vtable
    # alone doesn't establish which events reach the machine.
    require(family.data.startswith(bytes.fromhex("c7 04 24 4f 18 00 00"), 0x494fd),
            "display notification mask")
    for binary, base, targets in [(graphics, 0xa498, (0xa2e1, 0xa2e1)),
                                  (family, 0x49a40, (0x49795, 0x498fa))]:
        for index, pc in enumerate(targets):
            require(base + struct.unpack_from("<i", binary.data, base+4*index)[0] == pc,
                    f"mode notification {index+1} at {base:#x}")
    require(graphics.data.startswith(bytes.fromhex("ff 90 d0 0a 00 00"), 0x1a165) and
            graphics.data.startswith(bytes.fromhex("e8 c2 b0 ff ff"), 0x1a7bd), "VBL before did-change")
    family.expect(acc, 0x908, "17createDisplayPipeEP13IOFramebufferj")
    for display in ("IOAccelDisplayMachine", "IOAccelDisplayPipe"):
        require(family.slot(display, 0x5c0) == "__ZN9IOService5startEPS_" and
                family.slot(display, 0x5c8) == "__ZN9IOService4stopEPS_", display + " IOService lifecycle")
    family.expect("IOAccelSharedUserClient2", 0x990, "11sharedStartEv")
    family.expect("IOAccelDisplayMachine", 0x850, "4initEP22IOGraphicsAccelerator2")
    family.expect("IOAccelDisplayMachine", 0x860, "4stopEv")
    family.expect("IOAccelDisplayMachine", 0x858, "5startEP11IOPCIDevice")
    family.expect("IOAccelDisplayMachine", 0x8d8, "17found_framebufferEP13IOFramebuffer")
    family.expect(acc, 0x880, "18createEventMachineEv")
    family.expect(task, 0x118, "4initEP22IOGraphicsAccelerator2jPP16IORangeAllocator")
    family.expect(event, 0x228, "11signalStampEij")
    family.expect(event, 0x130, "19setStampBaseAddressEPVj")
    require(family.symbols["__ZN22IOGraphicsAccelerator218createEventMachineEv"] == 0x3e82e,
            "createEventMachine")
    # 25G342 locks the accelerator before configuration and waits for
    # IOSurfaceRoot with a null timeout. Pin the dispatch and argument sites.
    for pc, op in [(0x3a9a8, "49 8b 86 88 00 00 00 48 89 c7 e8"),
                   (0x3aa28, "ff 91 c0 09 00 00"), (0x3ace4, "ff 90 b0 09 00 00"),
                   (0x3af4e, "31 f6 e8"), (0x3b098, "ff 90 80 08 00 00"),
                   (0x3b159, "ff 90 00 0a 00 00"), (0x3f26b, "ff 90 48 0a 00 00"),
                   (0xddaf, "ff 91 d8 08 00 00"), (0xe04f, "ff 90 08 09 00 00"),
                   (0x3bd2d, "ff 90 d0 09 00 00"), (0x3e83b, "ff 90 88 08 00 00"), (0x3e873, "ff 90 18 01 00 00")]:
        require(family.data.startswith(bytes.fromhex(op), pc), f"factory dispatch {pc:#x}")
    for base, extent, pure in [(event, 0x2a8, {0x120, 0x258, 0x260, 0x270, 0x278} |
                              set(range(0x140, 0x228, 8))),
                              (fast, 0x300, set(range(0x2a0, 0x2c0, 8))), (task, 0x1a0, set())]:
        require({o for o in range(0, extent, 8) if family.slot(base, o) == "___cxa_pure_virtual"}
                == pure, base + " pure slots")
    family.check("IOAccelDevice2", "IOUserClient", 0x188, 0xca35)
    family.check("IOAccelSharedUserClient2", "IOUserClient", 0x168, 0x2aea1)
    family.check("IOAccelSubmitter2", "IOUserClient", 0x568, 0x183a7, 2)
    family.check("IOAccelCommandQueue", "IOAccelSubmitter2", 0x6a8, 0x44377)
    family.check("IOAccelSegmentResourceList", "OSObject", 0x58, 0x3389b)
    # Boot #12: inheriting both overloads passes a generic vtable comparison
    # but always returns null before the first resource can be prepared.
    require(0xa30 in QUEUE and family.symbols[family.slot("IOAccelCommandQueue", 0x9f0)] == 0x45e72
            and family.symbols[family.slot("IOAccelSegmentResourceList", 0x130)] == 0x33a68
            and icl.symbols[icl.slot("IGAccelCommandQueue", 0xa30)] == 0x2ab80,
            "25G342 requires the shmem-aware queue parser")
    family.check("IOAccelResource2", "OSObject", 0x180, 0x2108f, 2)
    family.check("IOAccelDisplayPipe", "IOService", 0x318, 0x491a3)
    family.check("IOAccelDisplayMachine", "IOService", 0x178, 0xdaff)
    family.expect(acc, 0xa48, "14newDisplayPipeEv")
    require({o for o in range(0, 0x8e8, 8) if family.slot("IOAccelDisplayMachine", o)
             == "___cxa_pure_virtual"} == set(MACHINE), "display machine pure slots")
    family.check("IOAccelMemory", "OSObject", 0xb0, 0x1c47)
    family.check("IOAccelSysMemory", "IOAccelMemory", 0x198, 0x53d65)
    family.check("IOAccelMemoryMap", "OSObject", 0x118, 0x52123)
    require({o for o in range(0, 0x1d0, 8) if family.slot("IOAccelMemoryMap", o)
             == "___cxa_pure_virtual"} == set(MEMORY_MAP), "memory map pure slots")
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
    require(icl.data.startswith(bytes.fromhex("48 8d 05 2d 4c 06 00 48 89 03"), 0x23f7b)
            and icl.data.startswith(b"IntelAccelerator\0", 0x88baf), "ICL accelName at config+0")
    require(family.data.startswith(b"%s: accelName must not NULL", 0x667d0)
            and re.search(r"(?m)^0*d1ca\s+callq\s+___strncpy_chk", family.asm), "get_name string copy")
    require(family.symbols["__ZN22IOGraphicsAccelerator225getMaxSingleSysMemorySizeEv"] == 0x40158,
            "Family2 wired texture budget")
    for site, code in [(0x3acd4, "4d 8d a6 88 0c 00 00"), (0x3a370, "48 89 87 88 0c 00 00"),
                       (0xd1b4, "48 8b b0 88 0c 00 00 ba 40 00 00 00"),
                       (0x3ba87, "49 89 86 48 03 00 00"), (0x4015c, "48 8b 87 48 03 00 00"),
                       (0x3b1a1, "ff 91 50 08 00 00"), (0x3d7f7, "ff 90 58 08 00 00"),
                       (0x3cb11, "ff 90 60 08 00 00"), (0x2b15c, "ff 90 90 09 00 00"),
                       (0x2d789, "48 89 83 00 01 00 00"), (0x2bca8, "48 8b b3 00 01 00 00"),
                       (0x3e22a, "ff 90 18 0a 00 00"), (0x3e304, "ff 90 e0 0a 00 00"),
                       (0x3e35d, "ff 90 10 0a 00 00"), (0x3e461, "ff 90 c0 05 00 00 84 c0"),
                       (0xd684, "ff 90 78 08 00 00"), (0xd111, "ff 90 68 08 00 00 48 89"),
                       (0x3f26b, "ff 90 48 0a 00 00"), (0x3f290, "ff 90 50 08 00 00 84 c0"),
                       (0x45e76, "31 c0 5d c3"), (0x45e8f, "48 8b 80 f0 09 00 00 5d ff e0"),
                       (0x4612d, "ff 90 30 0a 00 00 48 85 c0 0f 84 8f 02 00 00"),
                       (0x463cb, "41 bc 09 00 00 00"), (0x45c88, "41 c7 84 24 10 06 00 00 bd 02 00 e0"),
                       (0x26e28, "48 89 43 40"), (0x26e37, "4c 89 63 70"),
                       (0x54ae7, "4c 89 a0 d0 00 00 00"), (0x4a56a, "48 89 8b c8 00 00 00"),
                       (0x4a59e, "ff 90 58 08 00 00 48 85 c0"), (0x4d115, "ff 90 b8 08 00 00"),
                       (0x2ba42, "48 8b b3 00 01 00 00"), (0x2c0a7, "ff 90 40 01 00 00 84 c0"),
                       # 25G342 plane stride/offsets, defer and IRQ dispatch used by Display.inc.
                       (0x4d56e, "8b 47 54"), (0x4d578, "48 8b 47 48"), (0x4d582, "8b 47 50"),
                       (0x4c5b0, "48 6b c0 70 48 03 47 38 89 d1 48 8b 44 c8 20"),
                       (0x4f04a, "48 6b c0 70 48 03 47 38 89 d1 48 8b 44 c8 30"),
                       (0x4f060, "48 8b 47 38 89 f1 48 6b c9 70 f2 0f 10 44 08 48 f2 0f 10 4c 08 50"),
                       (0x4f07c, "48 8b 47 38 89 f1 48 6b c9 70 f2 0f 10 44 08 58 f2 0f 10 4c 08 60"),
                       (0x4d190, "8b 4e 58 85 c9 b8 42 40 01 e0 0f 45 c1"),
                       (0x4ca2a, "ff 90 a8 08 00 00"), (0x4cc8a, "48 c7 83 48 02 00 00 00 00 00 00"),
                       (0x4a89b, "80 bb 81 02 00 00 00 74 08 48 89 df e8 74 04 00 00"),
                       (0x4ad26, "83 bf a4 02 00 00 00"), (0x4ce3a, "ff 90 b0 08 00 00"),
                       (0x4ecad, "b9 b8 01 00 00"), (0x4cba2, "49 81 c5 a0 00 00 00"),
                       (0x4d43d, "49 81 c6 a0 00 00 00"), (0x4cbf3, "ff 90 b0 08 00 00 84 c0"),
                       (0x3eb3c, "ff 90 38 01 00 00 84 c0"), (0x26f8d, "48 8b 7b 40"),
                       (0x527fc, "ff 90 70 01 00 00 84 c0"),
                       (0x33c30, "8b 4f 0c"), (0x33c40, "48 8b 43 10 4a 8b 3c f8"),
                       (0x33c50, "ff 90 70 01 00 00"), (0x33c85, "ff 90 78 01 00 00"),
                       (0x45c4e, "ff 90 00 0a 00 00"), (0x45c88, "41 c7 84 24 10 06 00 00"),
                       (0x44210, "49 83 f9 08"), (0x44292, "45 8b 4f 04"),
                       (0x451a5, "41 8b 34 c6 41 8b 54 c6 04 49 8b 4c c6 08 4d 8b 44 c6 10"),
                       (0x45fe2, "41 8b 48 08"), (0x45ffd, "49 83 c0 10"),
                       (0x460e8, "45 8b 48 08 45 8b 68 0c"), (0x47165, "41 8b 4d 0c"),
                       (0x4d67a, "55 48 89 e5 5d c3"), (0x4785e, "48 8b 87 70 05 00 00"), (0x4786c, "48 8b 87 b0 05 00 00"),
                       (0x4787a, "8b 87 78 05 00 00"), (0x33aae, "49 6b ce 58"),
                       (0x45b50, "45 8b 4a 04"), (0x45847, "49 83 ff 07")]:
        require(family.data.startswith(bytes.fromhex(code), site), f"Family2 operand {site:#x}")
    pure = {o for o in range(0, 0xaf8, 8) if family.slot(acc, o) == "___cxa_pure_virtual"}
    require(pure == set(ACCEL) - {0x860, 0x868, 0xa10, 0xa18, 0xa48, 0xae0}, "17 pure accelerator slots")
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
    require(table + struct.unpack_from("<i", family.data, table+16)[0] == 0x3e254 and
            family.data.startswith(bytes.fromhex("41 80 bf cf 0c 00 00 00"), 0x3e254) and
            icl.data.startswith(bytes.fromhex("c6 43 47 01"), 0x240a6), "type 4 display client config")
    for kind, entry, slot in [(5, 0x3e224, 0xa18), (6, 0x3e357, 0xa10), (8, 0x3e2fe, 0xae0)]:
        delta, = struct.unpack_from("<i", family.data, table + 4 * kind)
        require(table + delta == entry and
                family.data[entry:entry + 12] == bytes.fromhex("49 8b 07 4c 89 ff ff 90") + struct.pack("<I", slot),
                f"newUserClient type {kind} -> {slot:#x}")
    for entry, address in ((0x6fbb0, 0xd080), (0x6fbe0, 0xd1a4)):
        require(struct.unpack_from("<Q", family.data, entry + 8)[0] == address, "Device config/name target")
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
        "XeEventMachine": adapters(icl, "IGAccelEventMachine", "XeEventMachine", EVENT),
        "XeAccelResource": adapters(icl, "IGAccelResource", "XeAccelResource", RESOURCE),
        "XeGraphics": adapters(icl, "IntelAccelerator", "XeGraphics", ACCEL),
        "XeFBClientControl": adapters(fb, "IntelFBClientControl", "XeFBClientControl", CONTROL),
        "XeAccelCommandQueue": adapters(family, "IOAccelCommandQueue", "XeAccelCommandQueue", QUEUE),
    }
    private["XeAccelResource"].update(adapters(family, resource, "XeAccelResource", RESOURCE_LIFE))
    private["XeDisplayPipe"] = adapters(icl, "IGAccelDisplayPipe", "XeDisplayPipe", PIPE)
    private["XeDisplayMachine"] = adapters(icl, "IGAccelDisplayMachine", "XeDisplayMachine", MACHINE)
    machine_start = family.slot("IOAccelDisplayMachine", 0x858)
    require(machine_start in allowed and family.symbols[machine_start] == 0xdc52, "Family2 PCI start")
    private["XeDisplayMachine"][0x858] = "__ZN16XeDisplayMachine5startEP11IOPCIDevice"
    verified = 0
    private["XeMemoryMap"] = adapters(icl, "IGAccelMemoryMap", "XeMemoryMap", MEMORY_MAP)
    # Inherited local text is callable only through the exported base table.
    loop = family.slot(acc, 0x688)
    require(loop == "__ZNK22IOGraphicsAccelerator211getWorkLoopEv" and
            family.symbols[loop] == 0x4349c and loop not in allowed, "Family2 workloop dispatch")
    require(icl.slot("IntelAccelerator", 0x5b0) == "__ZN9IOService15registerServiceEj" and
            icl.data.startswith(bytes.fromhex("ff 90 b0 05 00 00"), 0x209ff),
            "IntelAccelerator service publication")
    forward = {(acc, 0x688): "__ZNK10XeGraphics11getWorkLoopEv"}
    for parent, child, offsets in (
            (fast, "XeEventMachine", (0x230,)),
            (resource, "XeAccelResource", (0x18, 0x1b0, 0x1b8, 0x1c0, 0x1c8, 0x1d8)),
            ("IOAccelSysMemory", "XeSysMemory", (0x120, 0x168, 0x170)),
            ("IOAccelMemoryMap", "XeMemoryMap", (0x120, 0x168))):
        for off in offsets:
            require(family.slot(parent, off) not in allowed, "local method " + parent)
            label = f"_xe{parent}Base_{off:x}"
            forward[parent, off] = label
            private.setdefault(child, {})[off] = label
    for name, tables in {
        "XeGraphics": [
            (family, acc, "XeGraphics", 0xaf8, 0x1140),
            (family, fast, "XeEventMachine", 0x300, 0xd50),
            (family, task, "XeTask", 0x1a0, 0x258),
            (family, "IOAccelDisplayMachine", "XeDisplayMachine", 0x8e8, 0x1d0),
            (family, "IOAccelDisplayPipe", "XeDisplayPipe", 0x998, 0x3d8),
            (family, "IOAccelSysMemory", "XeSysMemory", 0x218, 0x198),
            (family, "IOAccelMemoryMap", "XeMemoryMap", 0x1d0, 0x120),
            (family, resource, "XeAccelResource", 0x280, 0x198),
            (family, "IOAccelDevice2", "XeAccelDevice", 0x9b0, 0x188),
            (family, "IOAccelSharedUserClient2", "XeAccelSharedUserClient", 0x9a8, 0x1f8),
            (family, "IOAccelCommandQueue", "XeAccelCommandQueue", 0xa90, 0x6a8)],
        "XeFramebuffer": [
            (control, agdc, "XeFBClientControl", 0x8a8, 0x118),
            (graphics, "IOFramebuffer", "XeFramebuffer", 0xaf8, 0x3b0)],
    }.items():
        if staged:
            bundle = staged / (name + ".kext/Contents")
            binary = bundle / "MacOS" / name
            info = (bundle / "Info.plist").read_bytes()
            require(info == (Path(name) / "Info.plist").read_bytes(), name + " staged plist")
        else:
            asm = (build / (name + ".s")).read_text()
            for source, parent, child, length, _ in tables:
                if child != "XeFramebuffer":
                    asm = inherit(source, parent, child, asm, length, private.get(child, {}))
            if name == "XeGraphics":
                asm += "\n.text\n"
                for (parent, off), label in forward.items():
                    asm += (f".globl {label}\n{label}:\n"
                            f"movq __ZTV{tag(parent)}@GOTPCREL(%rip), %rax\n"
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
                require(match["IOPropertyMatch"] == {"XeFramebufferReady": True} and
                        match["IOMatchCategory"] == "IOAccelerator" and
                        match["MetalPluginName"] == "XeMTLDriver", "Metal matching")
            else:
                require(match["IOMatchCategory"] == "IOFramebuffer" and
                        "IOPropertyMatch" not in match, "framebuffer must match before accelerator")
            (bundle / "Info.plist").write_bytes(info)
            objects = [build / src.with_suffix(".o").name for folder in ("core", "hw")
                       for src in sorted((Path(name) / folder).glob("*.cpp"))]
            if name == "XeFramebuffer":
                objects.append(build / "Bar0.o")
            run("xcrun", "clang", "-arch", "x86_64", "-nostdlib", "-Wl,-kext", output, *objects, "-o", binary)
        driver = staged / "XeMTLDriver.bundle/Contents" if staged else Path("XeMTLDriver")
        check_cold_match(ext, name, plistlib.loads(info)["IOKitPersonalities"][name],
                         plistlib.loads((driver / "Info.plist").read_bytes()))
        cores = (("Graphics", "AddressSpace", "PPGTT", "Session", "XeAccelCommandQueue", "GuCTransport", "GuCPhysCT", "PowerMgmt", "Bar0", "Forcewake") if name == "XeGraphics"
                 else ("Transaction", "DisplayPipe", "DisplayPipeSync", "Panel"))
        defined = run("nm", "-gjU", binary)
        for core in cores:
            require("__ZN2xe" + tag(core) in defined, name + " missing " + core)
        if name == "XeGraphics":
            require(("XeReserveMTL7D55V1" in defined) == (build != Path("build")), "reservation isolation")
            require(("XeAcquireMTL7D55V1" in defined) == (build != Path("build")),
                    "7D55 PCI provider isolation")
        result = Image(binary)
        result.check_module(plistlib.loads((bundle / "Info.plist").read_bytes()))
        if name == "XeGraphics":
            for (parent, off), label in forward.items():
                pc = result.symbols[label]
                disp, = struct.unpack_from("<i", result.data, pc + 3)
                jump = (bytes([0xff, 0x60, off+16]) if off+16 < 128 else
                        b"\xff\xa0" + struct.pack("<I", off+16))
                require(result.data[pc:pc+3] == bytes.fromhex("48 8b 05") and
                        result.pointer(pc+7+disp) == "__ZTV" + tag(parent) and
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
            if cls not in OBJECTS:
                result.expect(cls, 0x5c0, "5startEP9IOService")
                body = result.asm.split(f"__ZN{tag(cls)}5startEP9IOService:", 1)[1]
                start = re.split(r"(?m)^\S+:$", body, maxsplit=1)[0]
                if build != Path("build") and cls in ("XeGraphics", "XeFramebuffer"):
                    method = "7matches" if cls == "XeGraphics" else "6attach"
                    require("callq\t__ZN2xe4Bar0" + method in start, cls + " START=1")
                    # The superclass call uses the vtable symbol (+16).
                    # Calls via the object's address point use unadjusted slots.
                    # -V also symbolizes numeric displacements that coincide
                    # with unrelated text addresses. Read these slots with -v.
                    plain = run("otool", "-tv", binary).split(f"__ZN{tag(cls)}5startEP9IOService:", 1)[1]
                    plain = re.split(r"(?m)^\S+:$", plain, maxsplit=1)[0]
                    before, parent, after = plain.partition("callq\t*0x5d0(")
                    require(parent and "callq\t*0x5d0(" not in after, cls + " family start")
                    if cls == "XeGraphics":
                        def site(body, call):
                            found = re.search(r"(?m)^([0-9a-f]+)\s+callq\s+" + re.escape(call), body)
                            require(found, "cold start call " + call)
                            return int(found[1], 16)
                        require(site(start, "__ZN2xe8Graphics12awaitPrimaryEv") <
                                site(start, "__ZN2xe8Graphics8activateEv") <
                                site(plain, "*0x5d0(") <
                                site(start, "__ZN2xe6Routes6enableE") <
                                site(plain, "*0x5b0("), "GuC -> Family2 -> MSI -> publish")
                        require(all(b"XeGFX: " + text in result.data for text in
                                    (b"guc0_status=", b"ggtt_base=", b"GGTT verified us=", b"ADS ready us=",
                                     b"machine start", b"pipe init returned", b"pipe performTransaction",
                                     b"pipe done display=", b"pipe isTransactionComplete", b"pipe submit id=",
                                     b"internal resource init", b"internal resource returned", b"framebuffer prepare ok=", b"opened type=4",
                                     b"irq 2 begin", b"irq 16 primary=", b"irq 120 primary=", b"unsupported open")),
                                "cold GPU and post-online diagnostics")
                    else:
                        require("addMatchingNotification" in start and b"IOSurfaceRoot\0" in result.data
                                and b"XeFB: bklt=" in result.data, "nonblocking surface match and FB diagnostics")
                        require(b"XeFBServerOpened\0" in result.data and all(b"XeFB: " + text in result.data for text in
                                    (b"newUserClient type=0 returned", b"pipe VBL register", b"enableController", b"getApertureRange", b"setDisplayMode",
                                     b"bklt set", b"bklt published", b"setCursorImage", b"setCursorState",
                                     b"vendor_doDeviceAttribute")), "post-online framebuffer diagnostics")
                        keys = (b"IOFBDependentID\0", b"IOFBDependentIndex\0")
                        require("getRegistryEntryID" in start and before.count("callq\t*0x280(") >= 2
                                and all(key in result.data for key in keys),
                                "controller identity before framebuffer start")
                if build == Path("build"):
                    require("xorl\t%eax, %eax" in start and "callq" not in start and "jmp" not in start,
                            cls + " default start guard")
                result.expect(cls, 0x5c8, "4stopEP9IOService")
            alloc = f"__ZNK{tag(cls)}9MetaClass5allocEv"
            require(result.pointer(result.symbols[f"__ZTVN{tag(cls)}9MetaClassE"] + 16 + 0x88) == alloc
                    and alloc in result.symbols, cls + " allocator")
            body = result.asm.split(alloc + ":", 1)[1].split("retq", 1)[0]
            # Larger objects can have an out-of-line default constructor.
            ctor = f"__ZN{tag(cls)}C2Ev"
            construction = body
            if "callq\t" + ctor in body:
                construction = result.asm.split(ctor + ":", 1)[1].split("retq", 1)[0]
            require(f"${size:#x}, %edi" in body and "__ZN8OSObjectnwEm" in body and
                    f"__ZN{tag(base)}C2EPK11OSMetaClass" in construction, cls + " concrete allocation")
            overrides = {
                0: "D1Ev", 8: "D0Ev", 0x38: "12getMetaClassEv",
                0x5c0: "5startEP9IOService", 0x5c8: "4stopEP9IOService",
            }
            if cls in ("XeEventMachine", "XeDisplayPipe", "XeAccelResource"):
                overrides[0x90] = "4freeEv"
            if cls == "XeDisplayMachine" and build != Path("build"):
                for off in (0x868, 0x870):
                    pc = result.symbols[result.slot(cls, off)]
                    # Indirect call through Family::mode followed by AL=true
                    # and the epilogue. An untyped tail jump fails this check.
                    require(bytes.fromhex("ff 93 b8 01 00 00 b0 01 48 83 c4 08 5b 5d c3")
                            in result.data[pc:pc+0x50], f"mode bool return {off:#x}")
            if cls == "XeGraphics" and build != Path("build"):
                # The signed image must actually store the static driver name.
                pc = result.symbols["__ZN10XeGraphics19populateAccelConfigEP13IOAccelConfig"]
                body = result.data[pc:pc+48]
                addr = body.find(bytes.fromhex("48 8d 05"))
                require(addr >= 0 and body[addr+7:addr+10] == bytes.fromhex("48 89 06"),
                        "populateAccelConfig accelName store")
                require(body[addr+10:addr+14] == bytes.fromhex("c6 46 47 01"),
                        "type 4 display client enabled")
                name_pc = pc + addr + 7 + struct.unpack_from("<i", body, addr+3)[0]
                require(result.data.startswith(b"XeGraphics\0", name_pc), "static accelerator name")
            if cls == "XeGraphics":
                overrides.update({0x688: "11getWorkLoopEv", 0x778: client, 0x7e8: "13setPowerStateEmP9IOService"})
            elif cls.startswith("XeAccel"):
                overrides[0x850] = "14externalMethodEjP25IOExternalMethodArgumentsP24IOExternalMethodDispatchP8OSObjectPv"
            elif cls == "XeFramebuffer":
                overrides.update({
                    0x90: "4freeEv",
                    0x778: client,
                    0x6c0: "20callPlatformFunctionEPKcbPvS2_S2_S2_",
                    0x7e8: "13setPowerStateEmP9IOService",
                    0x9b8: "16enableControllerEv",
                    0xa10: "21getStartupDisplayModeEPiS0_",
                    0xa20: "13setGammaTableEjjjPv",
                    0xa30: "12getAttributeEjPm",
                    0xa38: "27getTimingInfoForDisplayModeEiP19IOTimingInformation",
                    0xa48: "18setDetailedTimingsEP7OSArray",
                    0xa50: "18getConnectionCountEv",
                    0xa58: "25setAttributeForConnectionEijm",
                    0xa60: "25getAttributeForConnectionEijPm",
                    0xa28: "12setAttributeEjm",
                    0xac0: "13hasDDCConnectEi",
                    0xac8: "11getDDCBlockEijjjPhPy",
                    0x9f8: "14setDisplayModeEii",
                    0xad0: "24registerForInterruptTypeEjPFvP8OSObjectPvES1_S2_PS2_",
                    0xad8: "19unregisterInterruptEPv",
                    0xae0: "17setInterruptStateEPvj",
                    0xa70: "14setCursorImageEPv",
                    0xa78: "14setCursorStateEiib",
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
    require(verified == 2868, "combined slot count")
    print(f"{build}: {verified}/2868 slots verified")


if __name__ == "__main__":
    main()
