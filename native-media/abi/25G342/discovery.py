# SPDX-License-Identifier: MIT
"""Offline 25G342 metadata audit. Never load a driver or write IORegistry."""
import plistlib
import subprocess
import sys
from pathlib import Path


def check(ok, label):
    if not ok:
        sys.exit("Discovery mismatch: " + label)


def plist(bundle):
    return plistlib.loads((bundle / "Contents/Info.plist").read_bytes())


def exports(bundle, stem):
    binary = bundle / "Contents/MacOS" / stem
    names = subprocess.check_output(["nm", "-gjU", binary], text=True).splitlines()
    check(sorted(names) == ["_AVD_CreateAVDAccelerator", "_AVD_DestroyAVDAccelerator"], stem)


check(subprocess.check_output(["sw_vers", "-buildVersion"], text=True).strip() == "25G342", "OS")
kdk = Path("/Library/Developer/KDKs/KDK_26.7.3_25G342.kdk/System/Library/Extensions")
icl = plist(kdk / "AppleIntelICLGraphics.kext")
family = plist(kdk / "IOAcceleratorFamily2.kext")
check(family["CFBundleIdentifier"] in icl["OSBundleLibraries"], "accelerator family")
personality = icl["IOKitPersonalities"]["Gen7"]
name = "AppleIntelICLGraphicsVADriver"
expected = dict(IOClass="IntelAccelerator", IOProviderClass="IOPCIDevice",
                IOMatchCategory="IOAccelerator", IODVDBundleName=name,
                IOVARendererID=0x1080080, IOGVACodec="Gen11",
                IOGVAHEVCDecode="2", IOGVAHEVCEncode="2", IOGVAXDecode="2")
for key, value in expected.items():
    check(personality[key] == value, key)
check("0x7d558086" not in personality["IOPCIPrimaryMatch"].lower().split(), "PCI")
check(name + ".bundle" in icl["GPUCompanionBundles"], "companion")
apple = Path("/System/Library/Extensions") / (name + ".bundle")
check(plist(apple)["CFBundleExecutable"] == name, "ICL executable")
exports(apple, name)
plugins = Path("/System/Library/Video/Plug-Ins")
for stem, key in (("AppleGVAHEVCDecoder", "IOGVAHEVCDecode"),
                  ("AppleGVAHEVCEncoder", "IOGVAHEVCEncode"),
                  ("AppleGVAVPXDecoder", "IOGVAXDecode"),
                  ("AppleVideoDecoder", "IOAVDAV1DecodeCapabilities")):
    classes = plist(plugins / (stem + ".bundle"))["CMClassImplementations"]
    check(any(c.get("CMDependencies", {}).get("IORegistryRequiredKey") == key
              for c in classes), stem)

bundle = Path(sys.argv[1])
meta = plist(bundle)
check(bundle.name == "XeVADriver.bundle", "bundle path")
check(meta == dict(CFBundleName=bundle.stem, CFBundleExecutable=bundle.stem,
                   CFBundleIdentifier="org.hacktion.XeVADriver", CFBundlePackageType="BNDL",
                   CFBundleSupportedPlatforms=["MacOSX"], CFBundleInfoDictionaryVersion="6.0",
                   CFBundleVersion="1", CFBundleShortVersionString="0.1"), "Xe metadata")
exports(bundle, bundle.stem)
print("25G342 KDK, CM dependencies, VA basename and two exports PASS (offline only)")
