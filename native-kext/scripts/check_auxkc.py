#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""25G342. Validate staged imports, then probe kmutil only in a disposable root."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


def run(*args, **kwargs):
    return subprocess.run(args, check=True, text=True, **kwargs)


def create(root, bundles, diagnostic=False):
    kc = root / "System/Library/KernelCollections"
    kc.mkdir(parents=True)
    versions = root / "System/Library/CoreServices"
    versions.mkdir()
    shutil.copyfile("/System/Library/CoreServices/SystemVersion.plist", versions / "SystemVersion.plist")
    boot = kc / "BootKernelExtensions.kc"
    system = kc / "SystemKernelExtensions.kc"
    aux = root / "AuxiliaryKernelExtensions.kc"
    for path in (boot, system):
        shutil.copyfile(Path("/System/Library/KernelCollections") / path.name, path)
    # kmutil interprets -B/-S/-A in the volume namespace. Use a unique
    # relative output and keep cwd inside the disposable root as well.
    args = ["kmutil", "create", "--new", "aux", "--arch", "x86_64", "--build", "25G342",
            "--volume-root", root, "--boot-path", boot.relative_to(root), "--system-path", system.relative_to(root),
            "--auxiliary-path", aux.name, "--kdk", KDK]
    args.extend(["--explicit-only", "--authentication"])
    if diagnostic:
        args.append("--allow-missing-kdk")
    for bundle in bundles:
        args.extend(["--bundle-path", bundle.relative_to(root)])
    print("Temporary create:", *args, flush=True)
    result = subprocess.run(args, cwd=root, timeout=180)
    if result.returncode or not aux.is_file() or not aux.stat().st_size:
        sys.exit("CREATE BLOCKED: no validated AuxKC. Import checks do not establish loadability.")
    report = run("kmutil", "inspect", "--auxiliary-path", aux, "--show-kext-uuids",
                 cwd=root, capture_output=True).stdout
    for bundle in bundles:
        binary = bundle / "Contents/MacOS" / bundle.stem
        uuid = run("dwarfdump", "--uuid", binary, capture_output=True).stdout.split()[1]
        if not any(uuid.lower() in line.lower() and "org.hacktion."+bundle.stem in line
                   for line in report.splitlines()):
            sys.exit("Temporary AuxKC does not identify "+bundle.stem)
    print("Temporary UUIDs matched, bytes", aux.stat().st_size)


KDK = Path("/Library/Developer/KDKs/KDK_26.7.3_25G342.kdk")
parser = argparse.ArgumentParser()
parser.add_argument("--isolated", action="store_true")
probes = parser.add_mutually_exclusive_group()
probes.add_argument("--create", action="store_true")
probes.add_argument("--diagnose-missing-kdk", action="store_true")
opt = parser.parse_args()
if os.geteuid()==0 or run("sw_vers", "-buildVersion", capture_output=True).stdout.strip()!="25G342":
    sys.exit("Requires unprivileged 25G342 host")
os.chdir(Path(__file__).resolve().parents[1])
help_text = run("kmutil", "create", "--help", capture_output=True).stdout
for flag in ("--new", "--volume-root", "--boot-path", "--system-path", "--auxiliary-path",
             "--allow-missing-kdk", "--bundle-path", "--kdk"):
    if flag not in help_text:
        sys.exit("kmutil option missing: "+flag)
stage = Path("/tmp/native-kext-usb-stage" + ("-isolated" if opt.isolated else ""))
if stage.is_symlink() or stage.stat().st_uid!=os.getuid() or any(p.is_symlink() for p in stage.rglob("*")):
    sys.exit("Invalid review package")
with tempfile.TemporaryDirectory(prefix="xe-auxkc-") as temp:
    root = Path(temp).resolve()
    copy = root / "review"
    shutil.copytree(stage, copy)
    run("shasum", "-a", "256", "-c", "SHA256SUMS", cwd=copy)
    bundles = [copy / (n+".kext") for n in ("XeFramebuffer","XeGraphics")]
    for bundle in bundles:
        run("codesign", "--verify", "--strict", bundle)
    run(sys.executable, "-B", "scripts/check_package.py", KDK, copy, str(int(opt.isolated)))
    run("shasum", "-a", "256", "-c", "SHA256SUMS", cwd=copy, stdout=subprocess.DEVNULL)
    print("Import preflight PASS. --allow-missing-kdk available.", flush=True)
    if opt.create or opt.diagnose_missing_kdk:
        create(root, bundles, opt.diagnose_missing_kdk)
