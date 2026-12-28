#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Read-only 25G342 review. Exit 0 covers offline checks only, never boot approval."""
import argparse
import hashlib
import json
from pathlib import Path
import plistlib
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
KDK = Path("/Library/Developer/KDKs/KDK_26.7.3_25G342.kdk")
BUILD = "25G342"
BUNDLES = ("XeFramebuffer.kext", "XeGraphics.kext", "XeMTLDriver.bundle")
AUX = [
    "记录目标卷组 UUID 与两个已签名 Mach-O UUID，核对依赖、_kmod_info 和入口点。",
    "在另行授权的隔离环境创建 AuxKC，核对两个 UUID 均匹配、无重复旧驱动、签名和加载策略通过。",
    "确认 XeFramebuffer 先附着、XeFramebufferReady 后 XeGraphics 唯一匹配。未完成前禁止引导。",
]
INSTALL = [
    "仅供另行授权后人工操作。先验证外部恢复引导、备份与原系统卷组 UUID，保留原系统默认启动项。",
    "磁盘工具显示所有设备。按容器标识复核空间，核对外置盘物理存储与原卷无重叠后，在指定容器添加独立 APFS 卷 XeTier3，禁止抹盘或分区。",
    "使用匹配 25G342 的完整安装器，显示所有磁盘并只选 XeTier3。核对新 System/Data 卷组 UUID 与原卷不同。",
    "只在测试卷审核双 Kext、Metal 插件及旧驱动隔离，完成 AuxKC 清单和加载批准。禁止修改 EFI、NVRAM、SSV 或降低安全策略。",
    "所有阻断项解除后经机主授权，从外部恢复引导菜单单次选择测试卷。核对驱动身份、诊断、内屏与首帧。",
]
ROLLBACK = [
    "0–15 秒：黑屏、超时或故障计数增加即停止测试，记录最后诊断，勿继续提交。",
    "15–30 秒：由机主关机并确认断电后移除外置实验盘，保留救援介质。禁止热拔。",
    "30–60 秒：由机主手动开机，从一次性菜单选择原卷组 UUID，失败则进入救援盘。",
    "登录后确认原驱动与桌面恢复，保留测试卷供分析。1 分钟仅为启动回滚的目标，未实测恢复耗时。",
]


def run(*args):
    return subprocess.check_output(args, cwd=ROOT, stderr=subprocess.PIPE, timeout=90)


def space(target=None):
    info = plistlib.loads(run("diskutil", "info", "-plist", "/"))
    root = info["APFSContainerReference"]
    containers = plistlib.loads(run("diskutil", "apfs", "list", "-plist"))["Containers"]
    selected, = [c for c in containers if c["ContainerReference"] == (target or root)]
    free = selected["CapacityFree"]
    if type(free) is not int or free < 0:
        raise ValueError("invalid APFS free space")
    if target is not None:
        if not target or not info.get("APFSVolumeGroupID") or not selected.get("APFSContainerUUID"):
            raise ValueError("missing target or APFS identity")
        original, = [c for c in containers if c["ContainerReference"] == root]
        def disks(c):
            devices = set()
            for store in c["PhysicalStores"]:
                match = re.fullmatch(r"(disk[0-9]+)s[0-9]+", store["DeviceIdentifier"])
                if not match:
                    raise ValueError("unidentified physical store")
                devices.add(match[1])
            if not devices:
                raise ValueError("missing physical store")
            return devices
        if target == root or disks(original) & disks(selected):
            raise ValueError("target shares the boot disk")
        if any(not isinstance(v["Name"], str) or v["Name"].casefold() == "xetier3"
               for c in containers for v in c["Volumes"]):
            raise ValueError("XeTier3 already exists, stop before creation")
    return (target or root), free, dict(root=root, root_group=info.get("APFSVolumeGroupID"),
        container_uuid=selected.get("APFSContainerUUID"), creation_candidate=bool(target),
        physical_stores=[s["DeviceIdentifier"] for s in selected.get("PhysicalStores", [])])


def version():
    return plistlib.loads((KDK / "System/Library/CoreServices/SystemVersion.plist").read_bytes())["ProductBuildVersion"]


def hashes(stage):
    if stage.is_symlink() or not stage.is_dir():
        raise ValueError("missing or linked review directory")
    files = {}
    for path in stage.rglob("*"):
        if path.is_symlink() or not (path.is_file() or path.is_dir()):
            raise ValueError("unsafe review entry")
        if path.is_file() and path != stage / "SHA256SUMS":
            files["./" + str(path.relative_to(stage))] = hashlib.sha256(path.read_bytes()).hexdigest()
    rows = (stage / "SHA256SUMS").read_text().splitlines()
    if not files or len(rows) != len(files) or set(rows) != {f"{v}  {k}" for k, v in files.items()}:
        raise ValueError("incomplete or stale SHA256SUMS")
    # Require the diagnostic contract in these exact signed START=1 images.
    # Presence of the strings establishes observability only.
    for name, keys in (("XeGraphics", ("sleep_d3hot_count", "wake_d0_count", "pm_error")),
                       ("XeFramebuffer", ("flip_drains", "flip_cancellations", "flip_pending", "wake_first_frames"))):
        binary = (stage / (name + ".kext") / "Contents/MacOS" / name).read_bytes()
        for key in keys:
            if key.encode() + bytes(1) not in binary:
                raise ValueError(f"{name} missing sleep diagnostic {key}")
    return {b: files[f"./{b}/Contents/MacOS/{Path(b).stem}"] for b in BUNDLES}


def signature(path):
    run("codesign", "--verify", "--strict", path)
    return "verified"


def aux_inputs(stage):
    uuids = {}
    for b in BUNDLES[:2]:
        binary = stage / b / "Contents/MacOS" / Path(b).stem
        uuid, = re.findall(r"UUID: ([0-9A-Fa-f-]{36}) \(x86_64\)", run("dwarfdump", "--uuid", binary).decode())
        if uuid in uuids.values() or "_kmod_info" not in run("nm", "-gjU", binary).decode().splitlines():
            raise ValueError("missing kmod entry or duplicate UUID")
        uuids[b] = uuid
    return dict(expected_uuids=uuids, linked=None, load_approved=None)


def discovery(stage):
    info = plistlib.loads((stage / "XeGraphics.kext/Contents/Info.plist").read_bytes())
    p = info["IOKitPersonalities"]["XeGraphics"]
    va = stage / "XeVADriver.bundle"
    if va.exists():
        run("codesign", "--verify", "--strict", va)
        run(sys.executable, "-B", "../native-media/abi/25G342/discovery.py", va)
    return dict(bundle=va.exists(), probe_verified=p["XeAppleGVAProbe"]["Verified"],
                published=p.get("IODVDBundleName"), renderer=p.get("IOVARendererID"),
                runtime_verified=False)


def context_status():
    # Optional live evidence only. An absent driver must never turn a package
    # audit into a claim about the booted kernel.
    try:
        rows = plistlib.loads(run("ioreg", "-a", "-r", "-c", "XeGraphics", "-d", "1"))
        if not isinstance(rows, list) or len(rows) != 1 or not isinstance(rows[0], dict):
            return dict(observed=False, ready=False)
        diag = rows[0]["XeGraphicsDiag"]
        keys = ("step", "failure", "context_capacity", "contexts_active", "compositor_guc_id",
                "contexts_quarantined", "contexts_banned", "contexts_restored", "contexts_refused",
                "context_submissions", "context_doorbells", "context_timeouts")
        values = {key: diag[key] for key in keys}
        if any(type(v) is not int or v < 0 for v in values.values()):
            raise ValueError("invalid counters")
        ready = (values["step"] in (9, 11) and not values["failure"] and
                 values["context_capacity"] == 6 and 2 <= values["contexts_active"] <= 6 and
                 values["compositor_guc_id"] == 4 and not values["contexts_quarantined"] and
                 values["context_doorbells"] >= values["context_submissions"] >= 2)
        return dict(observed=True, ready=ready, snapshot=values)
    except (OSError, subprocess.SubprocessError, plistlib.InvalidFileException, KeyError,
            TypeError, ValueError):
        return dict(observed=False, ready=False)


def sleep_status():
    # A snapshot alone cannot establish PC residency, frame latency or boot identity.
    try:
        def snapshot(name, keys):
            rows = plistlib.loads(run("ioreg", "-a", "-r", "-c", name, "-d", "1"))
            if not isinstance(rows, list) or len(rows) != 1:
                raise ValueError("non-unique service")
            diag = rows[0][name + "Diag"]
            values = {key: diag[key] for key in keys.split()}
            if any(type(v) is not int or v < 0 for v in values.values()):
                raise ValueError("invalid diagnostic")
            return values
        g = snapshot("XeGraphics", "failure sleep_d3hot_count wake_d0_count pm_error pci_pmcsr pci_command wake_count")
        f = snapshot("XeFramebuffer", "failure flip_drains flip_cancellations flip_pending wake_first_frames "
                     "pipe_active vbl_enabled refresh_hz bpc mode_error")
        pci = (not g["failure"] and not g["pm_error"] and 0 < g["sleep_d3hot_count"] ==
               g["wake_d0_count"] == g["wake_count"] and 0 <= g["pci_pmcsr"] < 65535 and
               not g["pci_pmcsr"] & 3 and g["pci_command"] < 65535 and g["pci_command"] & 6 == 6)
        flips = (not f["failure"] and not f["mode_error"] and not f["flip_pending"] and
                 f["pipe_active"] == f["vbl_enabled"] == 1 and f["refresh_hz"] == 120 and
                 f["bpc"] == 10 and f["flip_drains"] >= f["wake_first_frames"] == g["wake_count"] > 0)
        return dict(observed=True, ready=pci and flips, pci_ready=pci, anti_stall_ready=flips,
                    graphics=g, framebuffer=f)
    except (OSError, subprocess.SubprocessError, plistlib.InvalidFileException, KeyError, TypeError, ValueError):
        return dict(observed=False, ready=False, pci_ready=False, anti_stall_ready=False)


def audit(stage, minimum, target=None):
    errors = {}
    results = {}

    def check(key, probe):
        try:
            results[key] = probe()
        except subprocess.CalledProcessError as exc:
            errors[key] = (exc.stderr or b"").decode(errors="replace")[-600:] or str(exc)
        except (OSError, ValueError, TypeError, KeyError, plistlib.InvalidFileException,
                subprocess.TimeoutExpired) as exc:
            errors[key] = str(exc)

    check("apfs", lambda: space(target))
    if "apfs" in results and results["apfs"][1] < minimum:
        errors["apfs"] = "insufficient free space"
    for key, probe, expected in (("host", lambda: run("sw_vers", "-buildVersion").decode().strip(), BUILD),
                                 ("arch", lambda: run("uname", "-m").decode().strip(), "x86_64"),
                                 ("kdk", version, BUILD)):
        check(key, probe)
        if key in results and results[key] != expected:
            errors[key] = f"expected {expected}"
    check("sha256", lambda: hashes(stage))
    if "sha256" in results:
        for bundle in BUNDLES:
            check(bundle, lambda: signature(stage / bundle))
        check("start1_imports", lambda: run(sys.executable, "-B", "scripts/check_package.py",
                                           KDK, stage, "1", "--read-only").decode().splitlines())
        check("auxkc", lambda: aux_inputs(stage))
        check("va", lambda: discovery(stage))
    capabilities = dict(evidence="offline model and ABI checks only",
                        engines=["RCS0", "CCS0", "BCS0"], max_resources=32,
                        inline_mi_max_dwords=128, inline_profile_max_dwords=384, command_snapshot=True,
                        offline_profiles=["RCS0 reflected MRT/MSAA/vertex streams/indexed",
                                          "CCS0/RCS0 reflected direct walker + SLM",
                                          "BCS0 XY_BLOCK_COPY_BLT linear/Tile4"],
                        program_requires_immutable_state=True, tile4_slots=3, tile4_max=[2880, 1920],
                        allowed=["MI_NOOP", "MI_STORE_DATA_IMM", "MI_COPY_MEM_MEM", "MI_BATCH_BUFFER_END"],
                        general_draw_dispatch=False, reflected_direct_batches=True,
                        program_residency="sealed ISA, typed read-only PTEs, separate state",
                        iosurface_lookup="25G342 IOSurfaceRoot::lookupSurface(id, owner task)",
                        unsupported=["indirect MMIO", "enabled GS", "untrusted ISA"], surface_layouts=["BGRA8", "RGB10A2", "NV12", "P010"],
                        tile4_handoff="task authorization, GPU wait, exclusive DPT takeover after static drain, latch retirement",
                        physical_handoff_verified=False)
    capabilities["sleep_wake"] = dict(pmcsr="D0 -> D3hot -> D0, W1C protected, 10 ms D0 wait",
        anti_stall="verified GOP handback, cancel pending flip, rebase FRMCOUNT, first VBlank retirement",
        panel_owner="XePanelStep7D55V1", physical_sleep_verified=False)
    return dict(sleep_wake=sleep_status(), contexts=context_status(), capabilities=capabilities, dry_run=True, offline_ok=not errors, boot_ready=False, minimum_bytes=minimum,
                stage=str(stage), checks=results, errors=errors, auxkc_pending=AUX,
                blockers=["Physical D3hot, panel link owner, first frame latency and PC3-PC10 unverified",
                          "AuxKC UUID and load approval unverified", "VA runtime discovery unverified",
                          "Family2 inline segment delivery and IOSurface import/scanout unverified",
                          "Physical compositor identity, concurrent progress and slot recovery unverified"],
                install=INSTALL, rollback=ROLLBACK)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--stage", type=Path, default=ROOT / "build/review-1")
    parser.add_argument("--container", help="read-only pre-creation check of a separate APFS container")
    parser.add_argument("--min-gib", type=int, default=80, help="local planning threshold, default 80 GiB")
    args = parser.parse_args()
    if args.min_gib <= 0:
        parser.error("positive space threshold required")
    report = audit(args.stage.absolute(), args.min_gib << 30, args.container)
    print(json.dumps(report, ensure_ascii=False, indent=2))
    sys.exit(int(not report["offline_ok"]))
