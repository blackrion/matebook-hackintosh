# SPDX-License-Identifier: MIT
"""Inspect local review directories. Never execute staged code or enumerate volumes."""
import hashlib
import os
from pathlib import Path
from xml.parsers.expat import ExpatError
import plistlib
import re
import stat
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from scripts.output import BASE, publish

KDK = Path("/Library/Developer/KDKs/KDK_26.7.3_25G342.kdk/System/Library/Extensions")
GATES = {
    "platform": ("flmh-trim/FLMHPlatformNative.cpp", "FLMH_NATIVE_ALLOW_START"),
    "input": ("kext/FLMHTouchpad.hpp", "FLMH_INPUT_ALLOW_START"),
    "kext": ("abi/25G342/Gate.hpp", "XE_ALLOW_LIVE_HW_START"),
}
PACKAGES = {"platform": ("FLMHPlatformNative.kext",),
            "kext": ("XeGraphics.kext", "XeFramebuffer.kext", "XeMTLDriver.bundle"),
            "input": ("FLMHTouchpad.kext", "FLMHKeyboard.kext"), "media": ("XeVADriver.bundle",)}
LIMITS = {"platform": "未验证逐核 HWP、供电通知及睡醒，保留 EC、风扇和键盘背光",
          "kext": "未验证启动资源移交、显示恢复、120 Hz 与 Metal",
          "input": "要求 LPSS 禁用，禁止部署，已内建 i8042 和 MT2 0x44 输出，未验证触控及键盘传输",
          "media": "临时路径未获信任，未验证系统发现、硬件解码"}
IMPORT_MAPS = ("XeGraphics.imports.tsv", "XeFramebuffer.imports.tsv")
GRAPHICS_PROBES = ("xe_m1_live_probe", "xe_metal_live_probe")
GRAPHICS_TOOLS = ("parse_tier3_diag.py", "tier3_blackbox/README.md", "tier3_blackbox/collect_boot_diag.sh",
                  "tier3_blackbox/org.hacktion.tier3diag.plist")
MTL_DEVICE_CLASS = "XeMTLDevice"
MEDIA = "Discovery.md discovery.txt build.log signature.txt exports.txt deps.txt imports.txt offline.txt factory.txt contract.txt vecs.bin vecs.txt pipeline.txt encode.bin encode.txt".split()
KPI = ["System.kext/PlugIns/"+n for n in ("BSDKernel", "Mach", "IOKit", "Libkern")]
GRAPHICS = [provider for provider in KPI if not provider.endswith("/BSDKernel")] + ["IOGraphicsFamily", "IOPCIFamily"]
PROVIDERS = {
    "FLMHPlatformNative": KPI,
    "XeGraphics": GRAPHICS + ["IOAcceleratorFamily2", "IOSurface"],
    "XeFramebuffer": GRAPHICS + ["AppleGraphicsControl.kext/Contents/PlugIns/AppleGraphicsDeviceControl"],
    "FLMHKeyboard": KPI + ["IOHIDFamily"],
    "FLMHTouchpad": KPI + ["IOHIDFamily", "IOPCIFamily"],
}
LEGACY = re.compile(r"IntelXe|NMXAccel|NMXAGDC|NVRM|NVMTL|VoodooI2C|Vulkan|FFmpeg|libav(codec|util|format)|libanv|_anv_|_vk[A-Z]|_avcodec_", re.I)


# Check only isolated START=1 images. START=0 may dead-strip these paths.
DIAGNOSTICS = {
    "FLMHTouchpad": ("FLMHDiag", "FLMHStats", "typing_suppressed_frames", "timeout_releases"),
    "FLMHPlatformNative": ("FLMHPlatformDiag", "ObservedEPP", "package_epp_mask"),
    "XeGraphics": ("XeGraphicsDiag", "guc_stage", "irq_mode"),
    "XeFramebuffer": ("XeFramebufferDiag", "vbl_enabled", "pipe_active", "mode_id", "depth_index", "pixel_format", "refresh_hz"),
}


def diagnostic_keys(exe):
    keys = DIAGNOSTICS.get(exe.name, ())
    if keys:
        data = exe.read_bytes()
        for key in keys:
            require(key.encode()+b"\0" in data, f"{exe.name} missing diagnostic key {key}")
    return keys


def require(ok, message):
    if not ok:
        raise ValueError(message)


def directory(path):
    st = path.lstat()
    require(stat.S_ISDIR(st.st_mode) and st.st_uid == os.getuid() and not st.st_mode & 0o022
            and st.st_dev == Path("/tmp").stat().st_dev, f"unsafe directory {path}")
    return path


def locate(group, tmp=Path("/tmp")):
    root = directory(tmp/f"native-{group}-usb-stage")
    if group != "media":
        return root
    # Never fall back silently to an older successful review.
    choices = list(root.glob("review.*"))
    require(choices, "请先生成 native-media-usb-stage/review.*")
    return directory(max(choices, key=lambda p: (p.lstat().st_mtime_ns, p.name)))


def manifest(root, group):
    expected = {"REVIEW.txt"}
    if group == "media":
        expected.update(MEDIA)
    elif group == "kext":
        expected.update(IMPORT_MAPS, GRAPHICS_PROBES, GRAPHICS_TOOLS)
    for item in PACKAGES[group]:
        expected.update(item+"/Contents/"+p for p in
                        ("Info.plist", "MacOS/"+Path(item).stem, "_CodeSignature/CodeResources"))
    dirs = {str(parent) for name in expected for parent in Path(name).parents}
    files = set()
    def visit(folder):
        for path in directory(folder).iterdir():
            name = str(path.relative_to(root))
            st = path.lstat()
            if name in dirs:
                visit(path)
            else:
                require(stat.S_ISREG(st.st_mode) and st.st_nlink == 1 and
                        name in expected | {"SHA256SUMS"}, "unexpected or unsafe file "+name)
                files.add(name)
    visit(root)
    require(files == expected | {"SHA256SUMS"}, "missing package files")
    hashes = {}
    for line in (root/"SHA256SUMS").read_text().splitlines():
        m = re.fullmatch(r"([0-9a-f]{64})  (?:\./)?(.+)", line)
        require(m and m[2] in expected and m[2] not in hashes, "invalid manifest entry")
        hashes[m[2]] = m[1]
    require(hashes.keys() == expected, "incomplete SHA256SUMS")
    for name, digest in hashes.items():
        require(hashlib.sha256((root/name).read_bytes()).hexdigest() == digest, "SHA256 mismatch "+name)
    return hashlib.sha256((root/"SHA256SUMS").read_bytes()).hexdigest()


SOURCE_ONLY = os.environ.get("FLMH_SOURCE_ONLY") == "1"


def libraries(name):
    if SOURCE_ONLY and name in PROVIDERS:
        repo = Path(__file__).resolve().parents[2]
        folder = repo/"native-input/kext" if name == "FLMHTouchpad" else repo/"native-kext"/name
        if name == "FLMHKeyboard":
            folder = repo/"native-input/keyboard"
        if name == "FLMHPlatformNative":
            folder = repo/"native-platform/flmh-trim"
        return plistlib.loads((folder/"Info.plist").read_bytes())["OSBundleLibraries"]
    result = {}
    for provider in PROVIDERS.get(name, []):
        path = KDK/(provider+".kext")
        if (path/"Contents").is_dir():
            path /= "Contents"
        info = plistlib.loads((path/"Info.plist").read_bytes())
        result[info["CFBundleIdentifier"]] = info["CFBundleVersion"]
    return result


def metadata(item, info, ids, matches):
    name = Path(item).stem
    ident = "org.hacktion."+name
    require(isinstance(info, dict) and not LEGACY.search(str(info)), "legacy or invalid plist "+name)
    require(info.get("CFBundleIdentifier") == ident and ident not in ids and
            info.get("CFBundleExecutable") == name and
            info.get("CFBundlePackageType") == ("KEXT" if name in PROVIDERS else "BNDL"),
            "duplicate or invalid identity "+name)
    ids.add(ident)
    require(info.get("OSBundleLibraries", {}) == libraries(name), "KDK mismatch "+name)
    expected = {}
    if name in PROVIDERS:
        expected[name] = dict(IOProviderClass="IOPCIDevice", IOPCIPrimaryMatch="0x7d558086")
    if name in ("XeGraphics", "XeFramebuffer"):
        require("OSBundleRequired" not in info, "SystemKC dependency precludes early boot "+name)
        expected[name]["IOPCIClassMatch"] = "0x03000000&0xff000000"
    if name == "XeFramebuffer":
        expected[name].update(IOMatchCategory="IOFramebuffer", IOProbeScore=80000)
    if name == "XeMTLDriver":
        require(info.get("NSPrincipalClass") == MTL_DEVICE_CLASS, "unexpected Metal principal class "+name)
    if name == "XeGraphics":
        expected[name].update(IOPropertyMatch=dict(XeFramebufferReady=True),
                              IOMatchCategory="IOAccelerator", IOProbeScore=1000,
                              MetalPluginName="XeMTLDriver", MetalPluginClassName=MTL_DEVICE_CLASS,
                              XeAppleGVAProbe=dict(CandidateRendererID=0x01080001,
                                                   DiscoveryTypes=dict(IODVDBundleName="OSString",
                                                                       IOVARendererID="OSNumber"),
                                                   ICLReference=dict(IOGVACodec="Gen11"),
                                                   KE1Class=4, KE1Variant=2, Verified=False))
    if name == "FLMHPlatformNative":
        expected[name] = dict(IOProviderClass="IOPMPowerSource", IOMatchCategory=name)
    if name == "FLMHTouchpad":
        expected = dict(FLMHLpss=dict(IOProviderClass="IOPCIDevice", IOPCIPrimaryMatch="0x7e788086"))
    if name == "FLMHKeyboard":
        expected[name] = dict(IOProviderClass="FLMHSet1Provider")
    for cls, entry in expected.items():
        entry.update(IOClass=cls, CFBundleIdentifier=ident)
    require(info.get("IOKitPersonalities", {}) == expected, "unexpected PCI/ACPI match "+name)
    for p in expected.values():
        key = (p["IOProviderClass"], p.get("IOPCIPrimaryMatch", p.get("IONameMatch")), p.get("IOMatchCategory"))
        require(key not in matches, "duplicate match "+name)
        matches.add(key)


def command(*args):
    return subprocess.check_output(args, text=True, stderr=subprocess.STDOUT, timeout=30).strip()


def default_start(group):
    path, macro = GATES[group]
    value = macro_default(group, path, macro)
    if group == "input" and macro_default(group, "keyboard/FLMHKeyboard.hpp", "FLMH_KBD_ALLOW_START") != value:
        return None
    return value


def macro_default(group, path, macro):
    source = (Path(__file__).resolve().parents[2]/("native-"+group)/path).read_text()
    values = re.findall(r"^#define\s+"+macro+r"\s+([01])\s*$", source, re.M)
    return int(values[0]) if len(values) == 1 else None


def input_gate(root):
    verifier = Path(__file__).resolve().parents[2]/"native-input/abi/25G342/verify.py"
    for item in PACKAGES["input"]:
        name = Path(item).stem
        binary = root/item/"Contents/MacOS"/name
        imports = command("nm", "-ju", binary)
        require(not re.search("IOPCIDevice9metaClass|IOWorkLoop8workLoop|IOTimerEventSource16timerEventSource|"
                              "IOInterruptEventSource20interruptEventSource", imports), "active input imports")
        asm = command("otool", "-tvV", binary)
        for cls in ([name, "FLMHLpss"] if name == "FLMHTouchpad" else [name]):
            label = f"__ZN{len(cls)}{cls}5startEP9IOService:"
            lines = asm.split(label+"\n")
            require(len(lines) == 2 and [" ".join(line.split()[1:]) for line in lines[1].splitlines()[:5]]
                    == ["pushq %rbp", "movq %rsp, %rbp", "xorl %eax, %eax", "popq %rbp", "retq"],
                    cls+" start is not a disabled stub")
        if not SOURCE_ONLY:
            # The repository verifier writes a thin KDK image relative to cwd.
            with tempfile.TemporaryDirectory() as work:
                (Path(work)/"build").mkdir()
                subprocess.check_output([sys.executable, "-B", "-Werror", verifier, KDK.parent,
                                         binary.absolute(), "0"], cwd=work, timeout=30)


def gate(root, group, evidence=None):
    if group not in GATES:
        return None
    review = (root/"REVIEW.txt").read_text()
    modes = re.findall(r"START=([01])\b", review.partition("\n")[0])
    if group == "input":
        require(review.splitlines()[:1] == ["OFFLINE ONLY | 25G342 x86_64 | FLMH_INPUT_ALLOW_START=0 | FLMH_KBD_ALLOW_START=0"],
                "input requires START=0 for both drivers")
        modes = ["0"]
    if evidence is not None:
        evidence["staged_start"] = int(modes[0]) if len(modes) == 1 else "unknown"
    require(default_start(group) == 0, group+" source must default to START=0")
    require(modes == ["0"], f"{group} requires START=0, found {modes}")
    if group == "platform":
        for mode in (0, 1):
            require(f"START={mode} MH_KEXT_BUNDLE imports={(288, 314)[mode]} slots=266 pure=0 KDK=25G342 verified"
                    in review.splitlines(), "missing dual-mode KDK evidence")
        if not SOURCE_ONLY:
            command(sys.executable, "-B", "-Werror", Path(__file__).resolve().parents[1]/"flmh-trim/verify.py",
                    root/"FLMHPlatformNative.kext/Contents/MacOS/FLMHPlatformNative", "0")
    elif group == "input":
        input_gate(root)
    else:
        for name in ("XeGraphics", "XeFramebuffer"):
            asm = command("otool", "-tvV", root/(name+".kext")/"Contents/MacOS"/name)
            # Accept only the optimized x86_64 unconditional false stub.
            label = f"__ZN{len(name)}{name}5startEP9IOService:"
            require(re.search("^"+label+r"\n[0-9a-f]+\s+xorl\s+%eax, %eax\n[0-9a-f]+\s+retq$", asm, re.M),
                    name+" start is not a disabled stub")
    return 0


def inspect(root, group, ids, matches, evidence=None):
    digest = manifest(root, group)
    require(command("sw_vers", "-buildVersion") == "25G342" and command("uname", "-m") == "x86_64",
            "requires 25G342 x86_64")
    for item in PACKAGES[group]:
        bundle = root/item
        contents = bundle/"Contents"
        metadata(item, plistlib.loads((contents/"Info.plist").read_bytes()), ids, matches)
        binary = contents/"MacOS"/Path(item).stem
        command("codesign", "--verify", "--strict", bundle)
        require(command("lipo", "-archs", binary) == "x86_64", "wrong architecture "+item)
        deps = command("otool", "-L", binary).splitlines()[1:]
        require(not (item.endswith(".kext") and deps), "dynamic kext dependency")
        require(not LEGACY.search("\n".join(deps)+"\n"+command("nm", binary)), "legacy linkage "+item)
    if group == "kext":
        scripts = Path(__file__).resolve().parents[2]/"native-kext/scripts"
        for name in GRAPHICS_TOOLS:
            require((root/name).read_bytes() == (scripts/name).read_bytes(), "stale diagnostic tool "+name)
        for name in GRAPHICS_PROBES:
            command("codesign", "--verify", "--strict", root/name)
            require(command("lipo", "-archs", root/name) == "x86_64", "wrong architecture "+name)
    if evidence is not None:
        evidence.update(manifest_sha256=digest, signatures_verified=True)
    if group == "media" and not SOURCE_ONLY:
        abi = Path(__file__).resolve().parents[2]/"native-media/abi/25G342"
        require((root/"Discovery.md").read_bytes() == (abi/"Discovery.md").read_bytes(),
                "stale discovery contract")
        result = command(sys.executable, "-B", "-Werror", abi/"discovery.py", root/"XeVADriver.bundle")
        require(result == (root/"discovery.txt").read_text().strip(), "discovery report mismatch")
    gate(root, group, evidence)
    return digest


def audit(tmp=Path("/tmp")):
    ids, matches = set(), set()
    rows = ["# 原生独立 U 盘离线审阅 · 25G342 x86_64", "",
            "**禁止据此引导。未写入 U 盘，未实机引导验证。** 临时签名和同目录散列无法证明来源、系统信任或可加载性。",
            "", "| 子系统及产物 | 可离线打包 | 实机边界 |", "|---|---|---|"]
    evidence = []
    ok = True
    for group, items in PACKAGES.items():
        root = None
        try:
            root = locate(group, tmp)
            digest = inspect(root, group, ids, matches)
            status = "通过"
            evidence.append(f"- {root} · SHA256SUMS 摘要 `{digest}`")
        except (OSError, ValueError, KeyError, ExpatError, subprocess.SubprocessError, plistlib.InvalidFileException) as exc:
            ok = False
            status = "阻断"
            hint = f"请先生成 /tmp/native-{group}-usb-stage/ 并核对最新包" if root is None else ""
            evidence.append(f"- {root or group} · {exc} {hint}")
        rows.append(f"| {group} · {', '.join(items)} | {status} | {LIMITS[group]} |")
    rows.extend(["", "总装离线检查"+("通过" if ok else "阻断"), "",
                 "逐文件 SHA-256、严格签名、Bundle ID、匹配类别、KDK 依赖及旧栈链接检查。"
                 "7D55 的 IOAccelerator 与 IOFramebuffer 分开匹配。检查包清单、plist、动态依赖和符号表，未验证运行时绑定或排除隐藏代码。", "", *evidence])
    if SOURCE_ONLY:
        rows = [line.replace("KDK 依赖", "仓内 plist 依赖") for line in rows]
        rows.insert(2, "**受限模式，未校验 KDK，验收不完整。**")
    return ok, "\n".join(rows)+"\n"


if __name__ == "__main__":
    valid, report = audit()
    publish(BASE/("USB_SOURCE_ONLY.md" if SOURCE_ONLY else "NATIVE_USB_READINESS.md"), report)
    print(report, end="")
    sys.exit(int(not valid))
