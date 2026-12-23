"""Read-only system telemetry and status rendering."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import plistlib
import re
import subprocess
import sys
from typing import Any

from .paths import INTELXE_REPO, NATIVE_REPO, ROOT, TOOLS

UUID_RE = re.compile(r"[0-9A-Fa-f]{8}(?:-[0-9A-Fa-f]{4}){3}-[0-9A-Fa-f]{12}")
SAFE_BOOTARG_FLAGS = frozenset({
    "-intelxe_allow_mtl", "-intelxefb_allow_mtl", "-intelxe_nofb",
    "-flmhpm", "-hctput",
})
SAFE_BOOTARG_KV_RES: dict[str, re.Pattern[str]] = {
    "intelxe_surfvram": re.compile(r"^[0-3]$"),
    "flmhpmepp": re.compile(r"^(?:[0-9]|[1-9][0-9]|1[0-9]{2}|2[0-4][0-9]|25[0-5])$"),
    "flmhpmeppbat": re.compile(r"^(?:[0-9]|[1-9][0-9]|1[0-9]{2}|2[0-4][0-9]|25[0-5])$"),
    "hcpower": re.compile(r"^\d{1,2},\d{1,2}$"),
    "hcboost": re.compile(r"^\d{1,2}$"),
    "itlwm_mtl_internal_aux": re.compile(r"^[01]$"),
    "itlwm_he": re.compile(r"^[01]$"),
    "ibtidle": re.compile(r"^[01]$"),
    "revcpu": re.compile(r"^[01]$"),
}


def _capture(cmd: list[str], cwd: Path | None = None, timeout: int = 12) -> tuple[int, str]:
    try:
        cp = subprocess.run(
            cmd,
            cwd=str(cwd or ROOT),
            capture_output=True,
            text=True,
            errors="replace",
            timeout=timeout,
            env={**os.environ, "LC_ALL": "C"},
        )
        out = (cp.stdout or "") + (("\n" + cp.stderr) if cp.stderr else "")
        return cp.returncode, out.strip()
    except (OSError, subprocess.SubprocessError) as exc:
        return 1, str(exc)


def _sysctl(name: str) -> str:
    rc, out = _capture(["sysctl", "-n", name], timeout=4)
    return out.strip() if rc == 0 else ""


def _sanitize_bootargs(raw: str) -> dict[str, Any]:
    tokens = raw.split()
    allowed: list[str] = []
    for tok in tokens:
        if tok in SAFE_BOOTARG_FLAGS:
            allowed.append(tok)
        elif "=" in tok:
            k, v = tok.split("=", 1)
            rx = SAFE_BOOTARG_KV_RES.get(k)
            if rx and rx.fullmatch(v):
                allowed.append(tok)
    amfi_relaxed = any(
        t in ("amfi_get_out_of_my_way=1", "amfi_get_out_of_my_way=0x1")
        or t.startswith("amfi=")
        for t in tokens
    )
    return {"architectural_flags": allowed, "amfi_relaxed": amfi_relaxed}


def _git_summary(repo: Path) -> dict[str, Any]:
    module = repo in (INTELXE_REPO, NATIVE_REPO) and not (repo / ".git").exists()
    base = ROOT if module else repo
    if not repo.is_dir() or not (base / ".git").exists():
        return {"present": False}
    scope = ["--", repo.name] if module else []
    git = ["git", "--no-optional-locks"]
    rc_b, branch = _capture([*git, "rev-parse", "--abbrev-ref", "HEAD"], cwd=base)
    rc_h, log = _capture(
        [*git, "log", "-1", "--abbrev=12", "--format=%h%x00%s", *scope], cwd=base
    )
    if rc_h == 0 and log:
        head, _, subj = log.partition("\0")
    elif rc_b == 0:
        head, subj = "untracked", "no commits for this path"
    else:
        head, subj = "clean-room", "initial clean-room working tree"
    _, st = _capture([*git, "status", "--short", *scope], cwd=base)
    dirty_lines = [ln for ln in st.splitlines() if ln.strip()]
    return {
        "present": True,
        "branch": branch if rc_b == 0 else "main (unborn)",
        "head": head,
        "subject": subj,
        "dirty": bool(dirty_lines),
        "dirty_count": len(dirty_lines),
    }


def _disk_uuid(binary: Path) -> str:
    if not binary.is_file():
        return "missing"
    rc, out = _capture(["dwarfdump", "--uuid", str(binary)], timeout=6)
    if rc != 0:
        return "unreadable"
    m = UUID_RE.search(out)
    return m.group(0).upper() if m else "unknown"


def _verify_windowserver_nvmtl(nvmtl_bin: Path) -> tuple[str, bool]:
    """Check whether WindowServer currently maps the exact on-disk NVMTLDriver vnode."""
    if not nvmtl_bin.is_file():
        return "disk-missing", False
    try:
        st = nvmtl_bin.stat()
        disk_node = f"{st.st_dev}:{st.st_ino}"
    except OSError:
        return "disk-unreadable", False

    rc, pid_out = _capture(["pgrep", "-x", "WindowServer"], timeout=4)
    pid = pid_out.strip()
    if rc != 0 or not pid.isdigit():
        return "unknown (WindowServer pid unavailable)", False

    rc, lsof_out = _capture(["lsof", "-nP", "-a", "-p", pid, "-d", "txt", "-FfDin"], timeout=6)
    if rc != 0 or "\nftxt\n" not in lsof_out:
        return "unverified (lsof restricted without root)", False

    mapped_nodes: set[str] = set()
    for rec in lsof_out.split("\nftxt\n")[1:]:
        fields = {ln[0]: ln[1:] for ln in rec.splitlines() if ln}
        if fields.get("n") != str(nvmtl_bin):
            continue
        dev_hex, ino = fields.get("D", ""), fields.get("i", "")
        if re.fullmatch(r"0x[0-9a-fA-F]+", dev_hex) and ino.isdigit():
            mapped_nodes.add(f"{int(dev_hex, 16)}:{ino}")

    if not mapped_nodes:
        return "unverified (not visible in non-root lsof)", False
    if len(mapped_nodes) == 1 and disk_node in mapped_nodes:
        return f"verified-vnode ({disk_node})", False
    return f"vnode-mismatch ({sorted(mapped_nodes)} != {disk_node})", True


def _collect_driver_uuids() -> list[dict[str, Any]]:
    _, km = _capture(["kmutil", "showloaded"], timeout=10)
    loaded_map: dict[str, tuple[str, str]] = {}
    for line in km.splitlines():
        m = re.search(r"([A-Za-z0-9_.-]+)\s+\(([^)]+)\)\s+(" + UUID_RE.pattern + r")", line)
        if m:
            bundle_id, ver, uid = m.group(1), m.group(2), m.group(3).upper()
            short = bundle_id.split(".")[-1]
            loaded_map[short] = (ver, uid)

    platform_name = "FLMHPlatform" if "FLMHPlatform" in loaded_map else "FLMHHybridPM"
    targets = [
        ("IntelXe", None, "OC_ESP (boot KC)"),
        ("IntelXeFB", Path("/Library/Extensions/IntelXeFB.kext/Contents/MacOS/IntelXeFB"), "/Library/Extensions"),
        ("NMXAccel", Path("/Library/Extensions/NMXAccel.kext/Contents/MacOS/NMXAccel"), "/Library/Extensions"),
        ("NMXAGDC", Path("/Library/Extensions/NMXAGDC.kext/Contents/MacOS/NMXAGDC"), "/Library/Extensions"),
        (platform_name, None, "OC_ESP (boot KC)"),
        ("IntelHybridCores", None, "OC_ESP (boot KC)"),
    ]
    rows: list[dict[str, Any]] = []
    for name, disk_path, location in targets:
        ver, l_uid = loaded_map.get(name, ("not-loaded", "not-loaded"))
        d_uid = _disk_uuid(disk_path) if disk_path else "efi-managed"
        drift = (
            disk_path is not None
            and l_uid not in ("not-loaded", "unknown")
            and d_uid not in ("missing", "unreadable", "unknown")
            and l_uid != d_uid
        )
        rows.append({
            "component": name,
            "location": location,
            "loaded_version": ver,
            "loaded_uuid": l_uid,
            "disk_uuid": d_uid,
            "drift": drift,
        })

    nvmtl_bin = Path("/Library/GPUBundles/NVMTLDriver.bundle/Contents/MacOS/NVMTLDriver")
    ws_state, ws_drift = _verify_windowserver_nvmtl(nvmtl_bin)
    rows.append({
        "component": "NVMTLDriver.bundle",
        "location": "/Library/GPUBundles",
        "loaded_version": "userspace",
        "loaded_uuid": ws_state,
        "disk_uuid": _disk_uuid(nvmtl_bin),
        "drift": ws_drift,
    })
    return rows


def _fb_ioreg_props() -> dict[str, Any]:
    rc, out = _capture(["ioreg", "-a", "-r", "-c", "IntelXeFramebuffer", "-d", "1"], timeout=8)
    if rc != 0 or not out.startswith("<?xml"):
        return {}
    try:
        items = plistlib.loads(out.encode("utf-8"))
    except Exception:
        return {}
    if not items or not isinstance(items, list):
        return {}
    node = items[0]
    keys = (
        "IntelXeFBTile4Scanout",
        "IntelXeFBScanoutVersion",
        "IntelXeFBModes",
        "IntelXeFBGuard",
        "NVRMFlipWaitUs",
        "IOFBCurrentPixelClock",
        "IOFBCurrentPixelCount",
    )
    return {k: node.get(k) for k in keys if k in node}


def _daemon_cpu() -> dict[str, float]:
    rc, out = _capture(["ps", "-Ao", "pcpu,comm"], timeout=6)
    tracked = ("WindowServer", "PerfPowerServices", "coreaudiod", "airportd", "bluetoothd")
    res = {k: 0.0 for k in tracked}
    if rc != 0:
        return res
    for line in out.splitlines()[1:]:
        parts = line.strip().split(None, 1)
        if len(parts) != 2:
            continue
        try:
            cpu = float(parts[0])
        except ValueError:
            continue
        base = Path(parts[1]).name
        if base in res:
            res[base] = round(res[base] + cpu, 2)
    return res


def collect_status() -> dict[str, Any]:
    _, sw = _capture(["sw_vers"])
    fb_props = _fb_ioreg_props()
    pclk = fb_props.get("IOFBCurrentPixelClock")
    pcnt = fb_props.get("IOFBCurrentPixelCount")
    refresh_hz = round(float(pclk) / float(pcnt), 3) if pclk and pcnt else None

    return {
        "os": {
            "sw_vers": " | ".join(ln.strip() for ln in sw.splitlines() if ln.strip()),
            "cpu": _sysctl("machdep.cpu.brand_string"),
            "mem_gb": round(int(_sysctl("hw.memsize") or "0") / (1024 ** 3), 1),
            "sched": _sysctl("kern.sched"),
            "nperflevels": int(_sysctl("hw.nperflevels") or "0"),
            "perf0_logical": int(_sysctl("hw.perflevel0.logicalcpu") or "0"),
            "perf1_logical": int(_sysctl("hw.perflevel1.logicalcpu") or "0"),
            "bootargs_policy": _sanitize_bootargs(_sysctl("kern.bootargs")),
        },
        "repos": {
            "monorepo": _git_summary(ROOT),
            "intelxe_mtl": _git_summary(INTELXE_REPO),
            "matebook14_native": _git_summary(NATIVE_REPO),
            "snapdragon_ref": _git_summary(ROOT / "Snapdragon-Hackintosh"),
        },
        "drivers": _collect_driver_uuids(),
        "graphics_120hz": {
            "refresh_hz": refresh_hz,
            "fb_props": fb_props,
            "fb_pacing": _sysctl("debug.intelxefb_pacing"),
            "fb_frame_trace": _sysctl("debug.intelxefb_frame_trace_summary") or "unavailable (loaded kext predates IntelXeFrameTrace)",
            "fb_tile4_stats": _sysctl("debug.intelxefb_tile4_stats") or "unavailable (loaded kext predates E2-K2)",
            "surfvram": _sysctl("debug.intelxe.surfvram"),
            "surfvram_stats": _sysctl("debug.intelxe.surfvram_stats"),
            "sensors": _sysctl("debug.intelxe.sensors"),
            "disp_boost_stats": _sysctl("debug.intelxe.disp_boost_stats"),
            "present_us": _sysctl("debug.nmxaccel_present_us"),
            "present_window": _sysctl("debug.nmxaccel_present_window") or "unavailable (loaded kext predates window ring)",
            "vbl_due": _sysctl("debug.nmxaccel_vbl_due"),
            "vbl_nophase": _sysctl("debug.nmxaccel_vbl_nophase"),
            "vbl_miss": _sysctl("debug.nmxaccel_vbl_miss"),
        },
        "cpu_power": _cpu_power(),
        "daemons_cpu_pct": _daemon_cpu(),
    }


def _cpu_power() -> dict[str, Any]:
    sys.path.insert(0, str(TOOLS / "perf-suite"))
    try:
        from smc_snapshot import fresh_snapshot
    finally:
        sys.path.pop(0)
    raw, refresh = fresh_snapshot()
    return {
        "hc_stat": _sysctl("debug.hc_stat"),
        "flmhpm_smc": raw or "",
        "smc_refresh": refresh,
        "flmhpm_pl": _sysctl("debug.flmhpm.msr_pl_info"),
    }


def cmd_status(args: argparse.Namespace) -> int:
    data = collect_status()
    if args.json:
        print(json.dumps(data, indent=2, ensure_ascii=False))
        return 0

    os_info = data["os"]
    print("=== Hacktion Whole-System Native Mac Parity Status (Read-Only) ===")
    print(f"OS / CPU   : {os_info['sw_vers']} | {os_info['cpu']} ({os_info['mem_gb']} GB)")
    print(
        f"Scheduler  : kern.sched={os_info['sched']} | hw.nperflevels={os_info['nperflevels']} "
        f"(P-logical={os_info['perf0_logical']}, E-logical={os_info['perf1_logical']})"
    )
    ba = os_info["bootargs_policy"]
    print(f"Boot Flags : {' '.join(ba['architectural_flags'])} | amfi_relaxed={ba['amfi_relaxed']}")

    print("\n--- Active & Reference Repositories ---")
    for key, label in (
        ("monorepo", "matebook-hackintosh (root)"),
        ("intelxe_mtl", "intelxe-mtl"),
        ("matebook14_native", "matebook14-native"),
        ("snapdragon_ref", "Snapdragon-Hackintosh (ref)"),
    ):
        r = data["repos"][key]
        if not r.get("present"):
            continue
        dirty = f"dirty ({r['dirty_count']} paths)" if r.get("dirty") else "clean"
        print(f"  {label:<28} {r.get('branch')}@{r.get('head')} [{dirty}] - {r.get('subject')}")

    print("\n--- Loaded vs Disk Driver Identity ---")
    for d in data["drivers"]:
        flag = " [DRIFT: reboot/deploy needed]" if d["drift"] else ""
        print(
            f"  {d['component']:<20} ver={d['loaded_version']:<10} "
            f"loaded={d['loaded_uuid']}  disk={d['disk_uuid']}{flag}"
        )

    g = data["graphics_120hz"]
    print("\n--- 120 Hz Display, FrameTrace, Zero-Copy (E1/E2) & GPU Pacing ---")
    print(f"  Refresh / Tile4 FB : {g['refresh_hz']} Hz | IntelXeFBTile4Scanout={g['fb_props'].get('IntelXeFBTile4Scanout')}")
    print(f"  FrameTrace (R_flip): {g['fb_frame_trace']}")
    print(f"  Wave E1 surfvram   : mode={g['surfvram']} | {g['surfvram_stats']}")
    print(f"  Wave E2 DPT stats  : {g['fb_tile4_stats']}")
    print(f"  NMX present (us)   : {g['present_us']}")
    if "unavailable" not in g["present_window"]:
        print(f"  NMX rolling window : {g['present_window']}")
    print(f"  VBlank due/miss    : due={g['vbl_due']} | nophase={g['vbl_nophase']} | miss={g['vbl_miss']}")
    print(f"  GPU SLPC sensors   : {g['sensors']}")

    cp = data["cpu_power"]
    print("\n--- Hybrid CPU, Thermal/SMC & Daemon Hygiene ---")
    print(f"  IntelHybridCores   : {cp['hc_stat'] or 'n/a'}")
    print(f"  FLMHPlatform PL    : {cp['flmhpm_pl'] or 'n/a'}")
    print(f"  FLMHPlatform SMC   : {cp['flmhpm_smc'] or 'n/a'}")
    daemons = ", ".join(f"{k}={v}%" for k, v in data["daemons_cpu_pct"].items())
    print(f"  Daemon CPU         : {daemons}")
    return 0
