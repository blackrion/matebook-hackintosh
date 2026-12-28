# SPDX-License-Identifier: MIT
"""Publish one explicitly selected variant. Preserve previous review packages."""
import hashlib
import os
from pathlib import Path
import subprocess
import sys
import tempfile

work = Path(sys.argv[1])
mode = os.environ.get("FLMH_STAGE_ALLOW_START", "0")
if mode not in ("0", "1"):
    raise SystemExit("FLMH_STAGE_ALLOW_START must be 0 or 1")
root = work/mode
bundle = root/"FLMHPlatformNative.kext"
subprocess.run(["codesign", "--verify", "--strict", bundle], check=True)
report = "".join((work/f"{mode}.txt").read_text() for mode in (0, 1))
(root/"REVIEW.txt").write_text(
    f"OFFLINE ONLY | 25G342 x86_64 | FLMH_NATIVE_ALLOW_START={mode}\n"
    "DO NOT INSTALL. Ad hoc signature. No boot or hardware acceptance.\n" +
    ("ISOLATED USB EXPERIMENT ONLY. FLMHPlatformDiag: read-only HWP, ObservedEPP and package_epp_mask. No MSR writer. ACPI snapshots and keyboard restore. Isolate both EPP and backlight writers.\n"
     if mode == "1" else "Only START=0 included. No MSR writes or scheduler hooks.\n")+report)
lines = [hashlib.sha256(p.read_bytes()).hexdigest()+"  "+str(p.relative_to(root))
         for p in sorted(root.rglob("*")) if p.is_file()]
(root/"SHA256SUMS").write_text("\n".join(lines)+"\n")
subprocess.run(["shasum", "-a", "256", "-c", "SHA256SUMS"], cwd=root, check=True)
target = Path("/tmp/native-platform-usb-stage"+("-isolated" if mode == "1" else ""))
if target.is_symlink():
    raise SystemExit("unsafe target")
if target.exists():
    if not target.is_dir() or target.stat().st_uid != root.stat().st_uid:
        raise SystemExit("unexpected previous stage")
    backup = Path(tempfile.mkdtemp(dir="/tmp", prefix=target.name+".previous."))
    target.rename(backup/"stage")
root.rename(target)
print(target)
