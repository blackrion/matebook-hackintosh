# SPDX-License-Identifier: MIT
"""Verify scripts/va_contract.py against the real ordinary AVD factory source."""
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


def check(expected, **env):
    result = subprocess.run([sys.executable, "-B", "scripts/va_contract.py"],
                            env={**base, **env}, text=True, capture_output=True)
    if expected is None:
        assert result.returncode and not result.stdout, result
    else:
        assert not result.returncode and result.stdout.strip() == expected, result


ROOT = Path(__file__).resolve().parents[2]
SRC = ROOT / "native-media/avd_driver"
ABI = ROOT / "matebook14-native/tools/native-bringup/gva-abi"

base = {k: v for k, v in os.environ.items() if not k.startswith("XE_VA_") and k != "XE_ENABLE_VA"}
check("0")
check(None, XE_ENABLE_VA="1")
with tempfile.TemporaryDirectory() as tmp:
    bundle = Path(tmp) / "XeVADriver.bundle"
    binary = bundle / "Contents/MacOS/XeVADriver"
    binary.parent.mkdir(parents=True)
    shutil.copyfile(SRC / "Info.plist", bundle / "Contents/Info.plist")
    exports = Path(tmp) / "exports"
    exports.write_text("_AVD_CreateAVDAccelerator\n_AVD_DestroyAVDAccelerator\n")
    subprocess.run([
        "xcrun", "clang", "-arch", "x86_64", "-std=c11", "-Wall", "-Wextra", "-Werror",
        "-bundle", f"-Wl,-exported_symbols_list,{exports}", f"-I{ABI}",
        str(SRC / "factory.c"), str(SRC / "presentation.c"), "-o", str(binary),
    ], check=True)
    subprocess.run(["codesign", "--force", "--sign", "-", str(bundle)], check=True)
    settings = dict(XE_ENABLE_VA="1", XE_VA_BUNDLE=str(bundle))
    check(None, **settings, XE_VA_APPROVED_SHA256="0" * 64)
    check("1", **settings, XE_VA_APPROVED_SHA256=hashlib.sha256(binary.read_bytes()).hexdigest())
print("VA opt-in, digest, exports and real ordinary factory contract PASS")
