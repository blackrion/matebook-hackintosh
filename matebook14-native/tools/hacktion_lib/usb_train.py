#!/usr/bin/env python3
"""Validate a CI bundle and plan one OpenCore USB step. Never write a boot volume.

Only --stage-dir publishes files, in a fresh private directory under /tmp.
Issued commands are verification only. This tool cannot install, mount or restart.
"""
from __future__ import annotations

import argparse
from copy import deepcopy
from dataclasses import dataclass
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import plistlib
import re
import shutil
import stat
import subprocess
import sys
import tempfile
import uuid
from xml.parsers.expat import ExpatError

if not __package__:
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from hacktion_lib.ci_bundle import _sha256_file

GUID = "7C436110-AB2A-4BBB-A880-FE41995C9F82"
LADDER = {
    "baseline": (0, 0, 0),
    "psr1": (1, 0, 0),
    "psr2": (2, 0, 0),
    "dc5": (2, 5, 0),
    "dc6": (2, 6, 0),
    "vrr": (2, 6, 1),
    "hwpmerge": (2, 6, 1),
}
DISPLAY = ("intelxefb_psr", "intelxefb_dc", "intelxefb_vrr")
MANAGED = (*DISPLAY, "flmhpmmerge")
PREREQUISITES = ("-intelxe_allow_mtl", "-intelxefb_allow_mtl", "intelxefb_10bit=1",
                 "intelxefb_hdr=1", "intelxefb_bpc10=1", "intelxefb_dmc=1",
                 "-flmhpm", "flmhpmepp=48", "flmhpmeppbat=128")
S0IX = ("-s0ixlpssd3", "-s0ixecfilter", "-s0ixtpmidle", "s0ixltrignore=0x02000000",
        "-s0ixl12", "-s0ixl12noclkpm")
KEXTS = {
    "IntelXe": "io.github.yusufklncc.IntelXe",
    "FLMHPlatform": "com.flmh.FLMHPlatform",
    "IntelXeFB": "io.github.yusufklncc.IntelXeFB",
    "NMXAccel": "com.nullmoth.NMXAccel",
    "NMXAGDC": "com.nullmoth.NMXAGDC",
}
USB_KEXTS = ("IntelXe", "FLMHPlatform")
PLUGIN = "GPUBundles/NVMTLDriver.bundle"
RUNTIME = ("libLLVM.dylib", "libzstd.1.dylib")
MANIFEST = "SHA256SUMS.txt"
MOUNTS = Path("/Volumes")
TMP = Path("/tmp").resolve()


def require(ok, message):
    if not ok:
        raise ValueError(message)


def command(*args):
    result = subprocess.run([str(arg) for arg in args], capture_output=True, timeout=30)
    if result.returncode:
        detail = result.stderr.decode(errors="replace").strip().splitlines()
        reason = detail[0].split(": ", 1)[-1] if detail else f"exit {result.returncode}"
        raise ValueError(f"{Path(args[0]).name} {Path(args[-1]).name}: {reason}")
    return result.stdout


def local_path(path):
    """Reject redirected input roots, including a symlink in a parent component."""
    path = Path(path).expanduser().absolute()
    require(".." not in path.parts, "parent traversal in path")
    if path.parts[1:2] == ("tmp",):  # Darwin's /tmp is the system alias of /private/tmp.
        path = TMP.joinpath(*path.parts[2:])
    require(not path.is_relative_to(MOUNTS) and path.parts[1:2] and path.parts[1].casefold() not in
            {"volumes", "dev", "system", "library"}, "offline path required")
    for parent in reversed((path, *path.parents)):
        require(not parent.is_symlink(), "symlink in path")
    return path


def files(root):
    """Inventory only ordinary, single-link files below an immutable root."""
    require(not root.is_symlink() and root.is_dir(), f"missing or linked root {root.name}")
    device = root.stat().st_dev
    result = {}

    def fail(error):
        raise error

    for base, dirs, names in os.walk(root, onerror=fail):
        for name in dirs + names:
            path = Path(base) / name
            meta = path.lstat()
            require(not stat.S_ISLNK(meta.st_mode), f"symlink: {name}")
            require(meta.st_dev == device, f"nested mount: {name}")
            if stat.S_ISDIR(meta.st_mode):
                continue
            require(stat.S_ISREG(meta.st_mode) and meta.st_nlink == 1, f"non-regular or linked file: {name}")
            result[path.relative_to(root).as_posix()] = path
    return result


def digest(data):
    return hashlib.sha256(data).hexdigest()


def read_manifest(root, expected=None):
    inventory = files(root)
    require(MANIFEST in inventory, "missing SHA256SUMS.txt")
    manifest = inventory.pop(MANIFEST).read_bytes()
    identity = digest(manifest)
    if expected is not None:
        require(identity == expected.lower(), "manifest SHA-256 mismatch")
    sums = {}
    seen = set()
    for line in manifest.decode("utf-8").splitlines():
        match = re.fullmatch(r"([0-9a-fA-F]{64}) [ *](.+)", line)
        require(match, "malformed SHA256SUMS.txt")
        sha, name = match.groups()
        path = PurePosixPath(name)
        require(not path.is_absolute() and ".." not in path.parts and str(path) == name
                and "\\" not in name and name.casefold() not in seen, "unsafe or duplicate manifest path")
        seen.add(name.casefold())
        sums[name] = sha.lower()
    require(sums and sums.keys() == inventory.keys(), "manifest must cover exactly the CI bundle")
    for name, path in inventory.items():
        require(_sha256_file(path) == sums[name], f"SHA-256 mismatch: {name}")
    return identity, sums


def verify_code(path):
    command("/usr/bin/codesign", "--verify", "--deep", "--strict", path)


def check_package(path, identifier):
    info = plistlib.loads((path / "Contents/Info.plist").read_bytes())
    require(info.get("CFBundleIdentifier") == identifier and info.get("CFBundleExecutable") == path.stem,
            f"unexpected package identity: {path.name}")
    exe = path / "Contents/MacOS" / path.stem
    require(exe.is_file() and exe.stat().st_size > 0, f"empty executable: {path.name}")


def verify_bundle(root, expected=None):
    root = local_path(root)
    identity, sums = read_manifest(root, expected)
    mac = root / PLUGIN / "Contents/MacOS"
    for name in RUNTIME:
        path = mac / "air-runtime" / name
        require(path.is_file() and path.stat().st_size > 0, f"air-runtime missing or empty: {name}")
    print(f"SHA-256 {len(sums)}/{len(sums)} | manifest={identity} | air-runtime=2/2 | symlinks=0")
    packages = {root / "kexts" / f"{name}.kext": bid for name, bid in KEXTS.items()}
    packages[root / PLUGIN] = "com.nullmoth.NVMTLDriver"
    for package, identifier in packages.items():
        check_package(package, identifier)
    runtime = [mac / "nvmtl-air-dis", mac / "libnvmtl_translate.dylib",
               *(mac / "air-runtime" / name for name in RUNTIME)]
    for path in runtime:
        require(path.is_file() and path.stat().st_size, f"missing runtime: {path.name}")
        verify_code(path)
    # Also cover standalone binaries shipped next to the six packages.
    extras = [root / name for name in sums
              if not any((root / name).is_relative_to(p) for p in packages)
              and (name.endswith(".dylib") or (root / name).stat().st_mode & 0o111)]
    for path in extras:
        verify_code(path)
    # Report every package failure. Never repair signatures or change the verified input.
    errors = []
    for package in packages:
        try:
            verify_code(package)
        except ValueError as exc:
            errors.append(str(exc))
    print(f"codesign --verify --deep --strict | packages={len(packages)-len(errors)}/{len(packages)} "
          f"| runtime=4/4 | standalone={len(extras)}/{len(extras)}")
    require(not errors, " | ".join(errors))
    return identity, sums


@dataclass(frozen=True)
class Target:
    device: str
    guid: str
    mount: Path | None
    internal: bool


def disk_info(device):
    info = plistlib.loads(command("/usr/sbin/diskutil", "info", "-plist", device))
    require(isinstance(info, dict), "invalid disk metadata")
    return info


def verify_target(device, allow_internal=False):
    device = device.removeprefix("/dev/")
    match = re.fullmatch(r"(disk(?:0|[1-9][0-9]*))s[1-9][0-9]*", device)
    require(match, "expected a partition identifier such as disk4s1")
    parent = match[1]
    internal = parent == "disk0"
    require(not internal or (device == "disk0s5" and allow_internal),
            f"refusing {device}: protected internal disk")
    info = disk_info(device)
    require(info.get("DeviceIdentifier") == device and info.get("DeviceNode") == "/dev/" + device
            and info.get("WholeDisk") is False and info.get("ParentWholeDisk") == parent,
            "partition identity mismatch")
    disk_uuid = uuid.UUID(info.get("DiskUUID") or "")
    require(disk_uuid.int, "missing partition UUID")
    guid = str(disk_uuid).upper()
    if internal:
        require(info.get("Internal") is True and info.get("VolumeName") == "OC_ESP",
                "disk0s5 is not the internal OC_ESP")
        return Target(device, guid, None, True)
    require(info.get("Content") == "EFI" and info.get("FilesystemType") == "msdos", "not a FAT EFI partition")
    whole = disk_info(parent)
    require(whole.get("DeviceIdentifier") == parent and whole.get("WholeDisk") is True
            and whole.get("VirtualOrPhysical") == "Physical"
            and whole.get("Content") == "GUID_partition_scheme", "not a physical GPT parent")
    # diskutil's plist encodes “Protocol: USB / Device Location: External”
    # as BusProtocol=USB and a boolean Internal=false on both objects.
    for row in (info, whole):
        require(row.get("BusProtocol") == "USB" and row.get("Internal") is False
                and row.get("DeviceLocation", "External") == "External"
                and row.get("OSInternalMedia", False) is False, "external USB required")
    point = info.get("MountPoint")
    mount = Path(point) if point else None
    if mount:
        require(mount.parent == MOUNTS and mount.name not in (".", "..") and mount.is_dir()
                and not mount.is_symlink(), "unsafe mount point")
        by_path = disk_info(mount)
        require(by_path.get("DeviceIdentifier") == device and by_path.get("DiskUUID") == info["DiskUUID"],
                "mount and partition disagree")
    return Target(device, guid, mount, False)


def step_args(stage):
    args = [f"{key}={value}" for key, value in zip(DISPLAY, LADDER[stage])]
    if stage == "hwpmerge":
        args.append("flmhpmmerge=1")
    return args


def boot(config):
    return config["NVRAM"]["Add"][GUID]


def overlay(config, stage):
    """Only change the four managed options. Keep the sleep-lab suffix intact."""
    value = boot(config)["boot-args"]
    require(isinstance(value, str) and value.isascii() and value.isprintable(), "invalid boot-args")
    tokens = value.split()
    sleep = [t for t in tokens if "s0ix" in t.lower()]
    require(not sleep or tuple(sleep) == S0IX, "incomplete or conflicting S0ix arguments")
    rest = [t for t in tokens if t.partition("=")[0] not in MANAGED and t not in sleep]
    result = deepcopy(config)
    boot(result)["boot-args"] = " ".join(rest + step_args(stage) + sleep)
    return result


def validate_config(source, stage, scratch):
    config = plistlib.loads(source)
    candidate = overlay(config, stage)
    path = scratch / f"{stage}.plist"
    data = plistlib.dumps(candidate, sort_keys=False)
    with path.open("xb") as f:
        f.write(data)
    command("/usr/bin/plutil", "-lint", path)
    output = command("ocvalidate", path)
    require(b"OpenCore version 1.0.8!" in output and b"No issues found" in output,
            "expected clean ocvalidate 1.0.8 output")
    require(path.read_bytes() == data, "candidate changed during validation")
    restored = plistlib.loads(data)
    boot(restored)["boot-args"] = boot(config)["boot-args"]
    require(plistlib.dumps(restored) == plistlib.dumps(config), "unexpected non-boot-args change")
    return data


def check_base(config, stage):
    tokens = boot(config)["boot-args"].split()
    for token in PREREQUISITES:
        key = token.partition("=")[0]
        require([t for t in tokens if t.partition("=")[0] == key] == [token], f"expected baseline {token}")
    for name in USB_KEXTS:
        entries = [e for e in config["Kernel"]["Add"] if e["BundlePath"].casefold() == f"{name}.kext".casefold()]
        require(len(entries) == 1 and entries[0]["Enabled"] is True
                and entries[0]["BundlePath"] == f"{name}.kext"
                and entries[0]["ExecutablePath"] == f"Contents/MacOS/{name}"
                and entries[0]["PlistPath"] == "Contents/Info.plist", f"invalid boot entry: {name}")
    if stage != "baseline":
        current = [t for t in tokens if t.partition("=")[0] in MANAGED]
        previous = list(LADDER)[list(LADDER).index(stage) - 1]
        require(sorted(current) == sorted(step_args(previous)) or (previous == "baseline" and not current),
                f"expected previous stage {previous}")


def inspect_boot_collection():
    """Check the boot KC against the running kernel. The CI kexts are verified separately."""
    kc = "/System/Library/KernelCollections/BootKernelExtensions.kc"
    running = str(uuid.UUID(command("/usr/sbin/sysctl", "-n", "kern.uuid").decode().strip()))
    inspected = command("/usr/bin/kmutil", "inspect", "--show-kernel-uuid-only", "--boot-path", kc)
    ids = re.findall(rb"\b[0-9a-fA-F]{8}(?:-[0-9a-fA-F]{4}){3}-[0-9a-fA-F]{12}\b", inspected)
    require([v.decode().lower() for v in ids] == [running], "boot KC kernel UUID mismatch")
    return running


def scratch_parent():
    requested = Path(os.environ.get("TMPDIR") or "/tmp").resolve()
    return requested if requested.is_relative_to(TMP) and requested.stat().st_dev == TMP.stat().st_dev else TMP


def read_oc(target):
    require(not target.internal and target.mount, "need a mounted external EFI or an offline --config copy")
    efi = target.mount / "EFI"
    oc = efi / "OC"
    config = oc / "config.plist"
    require(not efi.is_symlink() and efi.is_dir(), "missing or redirected EFI directory")
    require(not any(p.name.casefold() == "microsoft" for p in efi.iterdir()), "refusing a Windows boot volume")
    for path in (efi, oc, config, oc / "Kexts"):
        require(not path.is_symlink() and path.stat().st_dev == target.mount.stat().st_dev,
                "linked or redirected OC path")
    require(config.is_file() and config.stat().st_nlink == 1, "invalid config.plist")
    return oc, config.read_bytes()


def offline_config(path):
    path = local_path(path)
    require(path.is_file() and path.stat().st_nlink == 1, "regular offline plist required")
    return path.read_bytes()


def copy_package(src, dst, bid):
    original = {name: _sha256_file(path) for name, path in files(src).items()}
    check_package(src, bid)
    shutil.copytree(src, dst, symlinks=True, copy_function=shutil.copy)
    copied = {name: _sha256_file(path) for name, path in files(dst).items()}
    require(original == copied, f"copy mismatch: {src.name}")
    return copied


def stage_destination(output, root):
    output = local_path(output)
    require(output != TMP and output.is_relative_to(TMP) and output.parent.stat().st_dev == TMP.stat().st_dev,
            "stage directory must be a new local path under /tmp")
    require(not output.is_relative_to(root) and not os.path.lexists(output), "refusing existing or nested output")
    return output


def publish(output, target, root, identity, sums, source, candidate, stage):
    """Publish a private offline payload and exact rollback bytes, never an ESP."""
    output = stage_destination(output, root)
    parent = output.parent.stat()
    require(not target.internal and target.mount, "staging requires a mounted external USB")
    running = inspect_boot_collection()
    require(verify_target(target.device) == target, "USB identity changed")
    oc, current = read_oc(target)
    require(current == source, "USB config changed")
    with tempfile.TemporaryDirectory(prefix=".usb-train-", dir=scratch_parent()) as tmp:
        plan = Path(tmp) / "plan"
        plan.mkdir(mode=0o700)
        before, after = {"config.plist": digest(source)}, {"config.plist": digest(candidate)}
        for label, data in (("rollback", source), ("candidate", candidate)):
            folder = plan / label
            (folder / "Kexts").mkdir(parents=True)
            (folder / "config.plist").write_bytes(data)
        for name in USB_KEXTS:
            rel = f"Kexts/{name}.kext"
            old = copy_package(oc / rel, plan / "rollback" / rel, KEXTS[name])
            new = copy_package(root / "kexts" / f"{name}.kext", plan / "candidate" / rel, KEXTS[name])
            prefix = f"kexts/{name}.kext/"
            require(new == {k[len(prefix):]: v for k, v in sums.items() if k.startswith(prefix)},
                    f"CI payload changed: {name}")
            verify_code(plan / "candidate" / rel)
            before.update({f"{rel}/{k}": v for k, v in old.items()})
            after.update({f"{rel}/{k}": v for k, v in new.items()})
        require(verify_target(target.device) == target and read_oc(target)[1] == source,
                "USB changed during staging")
        for name in USB_KEXTS:
            rel = f"Kexts/{name}.kext"
            current = {f"{rel}/{k}": _sha256_file(v) for k, v in files(oc / rel).items()}
            require(current == {k: v for k, v in before.items() if k.startswith(rel + "/")},
                    f"USB rollback source changed: {name}")
        require(read_manifest(root, identity)[1] == sums, "CI bundle changed during staging")
        manifest = dict(schema=1, stage=stage, device=target.device, partition_uuid=target.guid,
                        boot_kernel_uuid=running, ci_manifest_sha256=identity, relative_to="EFI/OC",
                        rollback=before, candidate=after)
        with (plan / "rollback.json").open("x") as f:
            json.dump(manifest, f, sort_keys=True, indent=2)
            f.write("\n")
            f.flush()
            os.fsync(f.fileno())
        # Bind the final rename to the original directory. Fail on a late path
        # swap or an existing destination, including an empty directory.
        fd = os.open(output.parent, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)
        try:
            require(os.path.samestat(parent, os.fstat(fd)), "stage parent changed")
            os.mkdir(output.name, 0o700, dir_fd=fd)
            os.rename(plan, output.name, dst_dir_fd=fd)
        finally:
            os.close(fd)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--bundle", type=Path, help="hydrated hacktion pull-ci output")
    parser.add_argument("--manifest-sha256", help="trusted SHA-256 of SHA256SUMS.txt, required for staging")
    parser.add_argument("--target", help="explicit USB partition, e.g. disk4s1")
    parser.add_argument("--allow-internal-disk0s5", action="store_true", help="OC_ESP metadata only")
    parser.add_argument("--stage", choices=LADDER, default="baseline")
    parser.add_argument("--config", type=Path, help="offline config copy for a dry run on unmounted USB")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--dry-run", action="store_true", help="read-only plan (default)")
    mode.add_argument("--stage-dir", type=Path, help="new directory under /tmp for one offline candidate and rollback")
    mode.add_argument("--check-ladder", type=Path, help="only validate seven disposable configs from an offline copy")
    args = parser.parse_args(argv)
    if args.check_ladder:
        if any((args.bundle, args.target, args.config, args.manifest_sha256, args.allow_internal_disk0s5)):
            parser.error("--check-ladder is a standalone structural check")
    elif not args.bundle or not args.target:
        parser.error("both --bundle and --target are required")
    if args.stage_dir and (args.config or args.allow_internal_disk0s5 or not args.manifest_sha256):
        parser.error("--stage-dir requires --manifest-sha256 and a mounted external target, without --config")
    try:
        if args.check_ladder:
            source = offline_config(args.check_ladder)
            with tempfile.TemporaryDirectory(dir=scratch_parent()) as tmp:
                for stage in LADDER:
                    validate_config(source, stage, Path(tmp))
                    print(f"{stage}: {' '.join(step_args(stage))}")
            print("plutil + ocvalidate 1.0.8: 7/7 (offline copies only)")
            return 0

        mode_name = "OFFLINE-STAGE" if args.stage_dir else "DRY-RUN"
        print(f"{mode_name} {args.stage} | {' '.join(step_args(args.stage))}")
        target = verify_target(args.target, args.allow_internal_disk0s5)
        if target.internal:
            print("disk0s5 | internal OC_ESP metadata only | staging disabled")
        else:
            print(f"{target.device} | USB External EFI | {'mounted' if target.mount else 'unmounted'}")
        root = local_path(args.bundle)
        identity, sums = verify_bundle(root, args.manifest_sha256)
        if target.internal:
            return 0
        source = offline_config(args.config) if args.config else read_oc(target)[1]
        check_base(plistlib.loads(source), args.stage)
        with tempfile.TemporaryDirectory(dir=scratch_parent()) as tmp:
            candidate = validate_config(source, args.stage, Path(tmp))
        print("plutil + ocvalidate 1.0.8: OK")
        if args.stage_dir:
            publish(args.stage_dir, target, root, identity, sums, source, candidate, args.stage)
            print(f"Offline plan: {args.stage_dir}/rollback.json")
        else:
            print("Offline plan only | kmutil inspect pending | no deployment")
        return 0
    except (OSError, ValueError, TypeError, KeyError, AttributeError, ExpatError, plistlib.InvalidFileException,
            subprocess.SubprocessError) as error:
        sys.stdout.flush()
        print(f"BLOCKED: {error}", file=sys.stderr, flush=True)
        return 1


if __name__ == "__main__":
    sys.exit(main())
