#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""25G342. Validate staged imports, then probe kmutil only in a disposable root."""
import argparse
import os
from pathlib import Path
import shlex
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
    aux = root / "AuxiliaryKernelCollection.kc"
    # --kdk resolves inside -R. Clone the installed kit, never the live volume.
    if not diagnostic:
        local = root / KDK.relative_to("/")
        local.parent.mkdir(parents=True)
        run("/bin/cp", "-cR", KDK, local)
        run("cmp", KDK / "System/Library/Kernels/kernel", local / "System/Library/Kernels/kernel")
    for path in (boot, system):
        shutil.copyfile(Path("/System/Library/KernelCollections") / path.name, path)
    # kmutil interprets -B/-S/-A in the volume namespace. Use a unique
    # relative output and keep cwd inside the disposable root as well.
    args = ["kmutil", "create", "--new", "aux", "--arch", "x86_64", "--build", "25G342",
            "--volume-root", root, "--boot-path", boot.relative_to(root), "--system-path", system.relative_to(root),
            "--auxiliary-path", aux.name, "--kdk", KDK]
    args.extend(["--explicit-only", "--authentication",
                 "-b", "org.hacktion.XeGraphics", "-b", "org.hacktion.XeFramebuffer"])
    if diagnostic:
        args.append("--allow-missing-kdk")
    for bundle in bundles:
        args.extend(["--bundle-path", bundle.relative_to(root)])
    print(shlex.join(map(str, args)), flush=True)
    with subprocess.Popen(args, cwd=root) as proc:
        try:
            status = proc.wait(timeout=180)
        except subprocess.TimeoutExpired:
            proc.kill()
            raise
    size = aux.stat().st_size if aux.is_file() else 0
    print(f"create pid={proc.pid} exit={status} bytes={size}", flush=True)
    if status or not size:
        # kmutil often hides the per-bundle validation failures on stderr.
        predicate = (f'processIdentifier == {proc.pid} AND process == "kmutil" AND '
                     '(eventMessage CONTAINS "XeGraphics" OR eventMessage CONTAINS "XeFramebuffer")')
        log = subprocess.run(["/usr/bin/log", "show", "--last", "4m", "--style", "compact",
                              "--predicate", predicate], text=True, capture_output=True, timeout=60)
        if log.returncode:
            print(log.stderr, file=sys.stderr)
        for line in dict.fromkeys(log.stdout.splitlines()):
            if str(root) in line and ("unable to load extension" in line or
                                     ("Invalid ownership" in line and line.endswith(".kext"))):
                print(line)
    inspect = ["kmutil", "inspect", "--auxiliary-path", aux, "--show-kext-uuids"]
    print(shlex.join(map(str, inspect)), flush=True)
    report = subprocess.run(inspect, cwd=root, text=True, stdout=subprocess.PIPE, timeout=60)
    rows = [line.split() for line in report.stdout.splitlines() if line.strip()]
    matches = 0
    for bundle in bundles:
        binary = bundle / "Contents/MacOS" / bundle.stem
        uuid = run("dwarfdump", "--uuid", binary, capture_output=True).stdout.split()[1]
        identifier = "org.hacktion." + bundle.stem
        entries = [row for row in rows if row[0] == identifier]
        found = sum(row[-1].strip("()").lower() == uuid.lower() for row in entries)
        print(identifier, uuid, "inspect matches", found)
        matches += int(found == len(entries) == 1)
    print(f"inspect exit={report.returncode} UUIDs={matches}/2")
    if status or not size or report.returncode or matches != 2:
        sys.exit("CREATE BLOCKED: no validated AuxKC. Import checks do not establish loadability.")
    print("Temporary AuxKC membership verified. No install or boot test.")


KDK = Path("/Library/Developer/KDKs/KDK_26.7.3_25G342.kdk")
parser = argparse.ArgumentParser()
parser.add_argument("--isolated", action="store_true")
probes = parser.add_mutually_exclusive_group()
probes.add_argument("--create", action="store_true")
probes.add_argument("--diagnose-missing-kdk", action="store_true")
parser.add_argument("--root-stage", type=Path, help="private 0:0 review directory directly under /tmp (create only)")
opt = parser.parse_args()
creating = opt.create or opt.diagnose_missing_kdk
notice = ("Owner only: create requires root and a private 0:0 review copy in a disposable /tmp sandbox. "
          "Never install or write to /Library or the running system.")
if creating and (os.geteuid() or not opt.root_stage):
    sys.exit(notice)
if not creating and (not os.geteuid() or opt.root_stage):
    sys.exit("Preflight requires an unprivileged user and no --root-stage")
if run("sw_vers", "-buildVersion", capture_output=True).stdout.strip() != "25G342":
    sys.exit("Requires 25G342 host")
os.chdir(Path(__file__).resolve().parents[1])
help_text = run("kmutil", "create", "--help", capture_output=True).stdout
for flag in ("--new", "--volume-root", "--boot-path", "--system-path", "--auxiliary-path",
             "--allow-missing-kdk", "--bundle-path", "--bundle-identifier", "--explicit-only", "--authentication", "--kdk"):
    if flag not in help_text:
        sys.exit("kmutil option missing: "+flag)
stage = Path("/tmp/native-kext-usb-stage" + ("-isolated" if opt.isolated else ""))
if creating:
    stage = opt.root_stage
    if stage.parent.resolve() != Path("/tmp").resolve() or stage.name in ("", ".", "..") or stage.stat().st_mode & 0o077:
        sys.exit(notice)
if not stage.is_dir() or stage.is_symlink() or stage.stat().st_uid != os.geteuid():
    sys.exit("Invalid review package")
for path in (stage, *stage.rglob("*")):
    st = path.lstat()
    if path.is_symlink() or not (path.is_file() or path.is_dir()):
        sys.exit("Invalid review package entry")
    if creating and (st.st_uid or st.st_gid or st.st_mode & 0o022):
        sys.exit(notice)
with tempfile.TemporaryDirectory(prefix="xe-auxkc-", dir="/tmp") as temp:
    root = Path(temp).resolve()
    copy = root / "review"
    shutil.copytree(stage, copy)
    if creating:
        # copytree creates new inodes. Only adjust the private sandbox copy.
        for path in (copy, *copy.rglob("*")):
            os.chown(path, 0, 0)
    run("shasum", "-a", "256", "-c", "SHA256SUMS", cwd=copy)
    bundles = [copy / (n+".kext") for n in ("XeFramebuffer","XeGraphics")]
    for bundle in [*bundles, copy / "XeMTLDriver.bundle", copy / "xe_m1_live_probe", copy / "xe_metal_live_probe"]:
        run("codesign", "--verify", "--strict", bundle)
    run(sys.executable, "-B", "scripts/check_package.py", KDK, copy, str(int(opt.isolated)))
    run("shasum", "-a", "256", "-c", "SHA256SUMS", cwd=copy, stdout=subprocess.DEVNULL)
    print("Import preflight PASS. --allow-missing-kdk available.", flush=True)
    print(notice, flush=True)
    if creating:
        create(root, bundles, opt.diagnose_missing_kdk)
