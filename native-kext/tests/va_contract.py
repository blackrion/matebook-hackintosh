# SPDX-License-Identifier: MIT
"""Build disposable VA fixtures. No driver installation or service access."""
import hashlib
import os
from pathlib import Path
import plistlib
import subprocess
import sys
import tempfile


def check(expected, **env):
    result = subprocess.run([sys.executable, "-B", "scripts/va_contract.py"],
                            env={**base, **env}, text=True, capture_output=True)
    if expected is None:
        assert result.returncode and not result.stdout, result
    else:
        assert not result.returncode and result.stdout.strip()==expected, result


base = {k:v for k,v in os.environ.items() if not k.startswith("XE_VA_") and k!="XE_ENABLE_VA"}
check("0")
check(None, XE_ENABLE_VA="1")
with tempfile.TemporaryDirectory() as tmp:
    bundle = Path(tmp) / "XeVADriver.bundle"
    binary = bundle / "Contents/MacOS/XeVADriver"
    binary.parent.mkdir(parents=True)
    (bundle / "Contents/Info.plist").write_bytes(plistlib.dumps(dict(
        CFBundleName=bundle.stem, CFBundleExecutable=bundle.stem,
        CFBundleIdentifier="org.hacktion.XeVADriver", CFBundlePackageType="BNDL",
        CFBundleSupportedPlatforms=["MacOSX"], CFBundleInfoDictionaryVersion="6.0",
        CFBundleVersion="1", CFBundleShortVersionString="0.1")))
    for replay in (1, 0):
        subprocess.run(["clang", "-arch", "x86_64", "-bundle", "-x", "c", "-", "-o", binary,
                        "-DREPLAY="+str(replay)], check=True, text=True, input=r'''
#include "matebook14-native/tools/native-bringup/gva-abi/avd_abi_25g342.h"
static avd_table table;
int32_t AVD_CreateAVDAccelerator(avd_table **out,const avd_input *in,avd_info *info) {
    if (REPLAY || !in || in->reserved0[0]) return 5;
    *out=&table;
    *info=(avd_info){.renderer=0x01080001,.capabilities=&table,.name_prefix="XeVADriver"};
    return 0;
}
int32_t AVD_DestroyAVDAccelerator(avd_table *t) { return t!=&table; }
''', cwd="..")
        subprocess.run(["codesign", "--force", "--sign", "-", bundle], check=True)
        settings = dict(XE_ENABLE_VA="1", XE_VA_BUNDLE=str(bundle))
        check(None, **settings, XE_VA_APPROVED_SHA256="0"*64)
        check(None if replay else "1", **settings,
              XE_VA_APPROVED_SHA256=hashlib.sha256(binary.read_bytes()).hexdigest())
print("VA opt-in, digest, exports, replay rejection and ordinary factory fixture PASS")
