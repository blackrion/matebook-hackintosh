# SPDX-License-Identifier: MIT
"""Validate identifiers and exact dependencies of the copied artifacts."""
from pathlib import Path
import hashlib
import plistlib
import subprocess
import sys

ext = Path(sys.argv[1]) / "System/Library/Extensions"
stage = Path(sys.argv[2])
mode = {"0": False, "1": True}[sys.argv[3]]


def info(directory):
    path = directory / "Contents/Info.plist"
    if not path.exists():
        path = directory / "Info.plist"
    return plistlib.loads(path.read_bytes())


shared = ["IOGraphicsFamily", "IOPCIFamily"] + [
    "System.kext/PlugIns/" + n for n in ("BSDKernel", "Mach", "IOKit", "Libkern")]
for name, providers in {
    "XeGraphics": shared + ["IOAcceleratorFamily2", "IOSurface"],
    "XeFramebuffer": shared + ["AppleGraphicsControl.kext/Contents/PlugIns/AppleGraphicsDeviceControl"],
    "XeMTLDriver": [],
}.items():
    bundle = stage / (name + (".kext" if providers else ".bundle"))
    data = info(bundle)
    if (data != info(Path(name)) or data["CFBundleIdentifier"] != "org.hacktion." + name
            or data["CFBundleExecutable"] != name):
        sys.exit("Unexpected metadata for " + name)
    if name == "XeGraphics":
        personality = data["IOKitPersonalities"][name]
        probe = personality["XeAppleGVAProbe"]
        icl = info(ext / "AppleIntelICLGraphics.kext")["IOKitPersonalities"]
        generations = {entry.get("IOGVACodec") for entry in icl.values()}
        if ("IOGVACodec" in personality or probe["Verified"] is not False
                or probe["CandidateRendererID"] != 0x01080001
                or (probe["KE1Class"], probe["KE1Variant"]) != (4, 2)
                or probe["ICLReference"]["IOGVACodec"] not in generations):
            sys.exit("Unexpected AppleGVA probe metadata")
    expected = {}
    for provider in providers:
        p = info(ext / (provider + ".kext"))
        expected[p["CFBundleIdentifier"]] = p["CFBundleVersion"]
    if data.get("OSBundleLibraries", {}) != expected:
        sys.exit(f"{name} requires {expected}")
    binary = bundle / "Contents/MacOS" / name
    if providers and len(subprocess.check_output(["otool", "-L", binary]).splitlines()) != 1:
        sys.exit("Dynamic dependency in " + name)
    if providers:
        fields = ("dispatch_faults missed_irq fallback_wakeups tlb_rt_us rc6_transitions mc6_transitions hang reset banned_clients"
                  if name == "XeGraphics" else
                  "vbl_miss steady_miss late_prod psr2_entries fbc_active bpc10_active")
        image = binary.read_bytes()
        if name == "XeGraphics":
            if any(key in image for key in (b"XeBootLeaseMTL7D55V1", b"XePowerLeaseMTL7D55V1")):
                sys.exit("Unexpected external boot or power handoff")
            manifest = Path("../intelxe-mtl/firmware/probe-guc.sha256").read_text()
            expected, = [line.split()[0] for line in manifest.splitlines() if "i915/mtl_guc_70.bin" in line]
            header = bytes.fromhex("06000000e1000000")
            locations = (i for i in range(len(image)) if image.startswith(header, i))
            copies = sum(hashlib.sha256(image[i:i+320320]).hexdigest() == expected for i in locations)
            if copies != int(mode):
                sys.exit("GuC 70.53.0 CSS digest or START isolation mismatch")
        if any(field.encode() + b"\0" not in image for field in fields.split()):
            sys.exit("Missing XeCounters dictionary fields in " + name)
        # The registration code is compiled out of the guarded start path.
        serializer = b"__ZN12OSSerializer9forTarget" in subprocess.check_output(["nm", "-ju", binary])
        if serializer != mode or (b"XeCounters\0" in image) != mode:
            sys.exit("XeCounters registration disagrees with START in " + name)
    print(name, "verified", len(expected), "exact KDK dependencies")
