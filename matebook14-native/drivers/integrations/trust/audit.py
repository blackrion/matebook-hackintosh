"""Read-only review of an independently built NMTrust bundle."""

import argparse, hashlib, subprocess, plistlib
from pathlib import Path

a = argparse.ArgumentParser()
a.add_argument("bundle", type=Path, nargs="?")
b = a.parse_args().bundle
if not b:
    print("dry run: no bundle selected")
    exit()
b = b.resolve(strict=True)
if (
    not b.is_relative_to("/private/tmp")
    or any(x.startswith("efi-backup-") for x in b.parts)
    or b.name != "NMTrust.kext"
    or any(x.is_symlink() for x in b.rglob("*"))
):
    a.error("only isolated temporary bundles")
exe = b / "Contents/MacOS/NMTrust"
if (
    plistlib.loads((b / "Contents/Info.plist").read_bytes())["CFBundleExecutable"]
    != exe.name
):
    a.error("wrong executable")
subprocess.run(["codesign", "--verify", "--strict", b], check=True)
if b"_kmod_info" not in subprocess.check_output(["nm", exe]):
    a.error("missing kmod")
print(hashlib.sha256(exe.read_bytes()).hexdigest())
