"""Read-only system telemetry and status rendering."""
from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
import ctypes
import json
import os
from pathlib import Path
import plistlib
import re
import struct
import subprocess
import sys
from typing import Any
import uuid

from sysutil import amfi_relaxed_flags, parse_sysctl_batch_output
from .paths import INTELXE_REPO, NATIVE_REPO, ROOT, TOOLS

if str(TOOLS / "perf-suite") not in sys.path:
    sys.path.insert(0, str(TOOLS / "perf-suite"))

import hardware_snapshot as hardware
from smc_snapshot import fresh_snapshot as _fresh_smc, smc_domains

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

_STATUS_SYSCTL_KEYS: tuple[str, ...] = (
    "machdep.cpu.brand_string",
    "hw.memsize",
    "hw.physicalcpu",
    "hw.logicalcpu",
    "hw.activecpu",
    "kern.sched",
    "hw.nperflevels",
    "hw.perflevel0.logicalcpu",
    "hw.perflevel1.logicalcpu",
    "kern.bootargs",
    "debug.intelxefb_pacing",
    "debug.intelxefb_frame_trace_summary",
    "debug.intelxefb_tile4_stats",
    "debug.intelxe.surfvram",
    "debug.intelxe.surfvram_stats",
    "debug.intelxe.sensors",
    "debug.intelxe.disp_boost_stats",
    "debug.nmxaccel_present_us",
    "debug.nmxaccel_present_window",
    "debug.nmxaccel_vbl_due",
    "debug.nmxaccel_vbl_nophase",
    "debug.nmxaccel_vbl_miss",
    "debug.hc_stat",
    "debug.flmhpm.msr_pl_info",
    *hardware.KEYS,
)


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


def _sysctl_batch(names: tuple[str, ...] | list[str]) -> dict[str, str]:
    """Query multiple sysctl keys in one process invocation, preserving multiline values."""
    result = {k: "" for k in names}
    if not names:
        return result
    rc, out = _capture(["sysctl", "-i", *names], timeout=5)
    if rc != 0 and not out:
        return result
    result.update(parse_sysctl_batch_output(out, names))
    return result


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
    flags = amfi_relaxed_flags(raw)
    amfi_relaxed = True if flags is None else bool(flags)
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


def _macho_uuid(binary: Path) -> str | None:
    """Read LC_UUID directly from a 64-bit Mach-O header (<0.1ms) without spawning dwarfdump."""
    try:
        with binary.open("rb") as f:
            hdr = f.read(32)
            if len(hdr) < 32:
                return None
            magic = struct.unpack_from("<I", hdr, 0)[0]
            if magic != 0xFEEDFACF:  # MH_MAGIC_64
                return None
            ncmds, sizeofcmds = struct.unpack_from("<II", hdr, 16)
            if sizeofcmds > 4 * 1024 * 1024:
                return None
            cmds = f.read(sizeofcmds)
        off = 0
        for _ in range(ncmds):
            if off + 8 > len(cmds):
                break
            cmd, cmdsize = struct.unpack_from("<II", cmds, off)
            if cmdsize < 8 or off + cmdsize > len(cmds):
                break
            if cmd == 0x1B and cmdsize >= 24:  # LC_UUID
                return str(uuid.UUID(bytes=cmds[off + 8:off + 24])).upper()
            off += cmdsize
    except OSError:
        return None
    return None


def _disk_uuid(binary: Path) -> str:
    if not binary.is_file():
        return "missing"
    fast = _macho_uuid(binary)
    if fast is not None:
        return fast
    rc, out = _capture(["dwarfdump", "--uuid", str(binary)], timeout=6)
    if rc != 0:
        return "unreadable"
    m = UUID_RE.search(out)
    return m.group(0).upper() if m else "unknown"


_NATIVE_KEXTS = ("XeGraphics", "XeFramebuffer", "FLMHPlatformNative", "FLMHTouchpad", "FLMHKeyboard")
_TRACKED_KEXT_BUNDLES = (
    *("org.hacktion." + name for name in _NATIVE_KEXTS),
    "io.github.yusufklncc.IntelXe",
    "io.github.yusufklncc.IntelXeFB",
    "com.nullmoth.NMXAccel",
    "com.nullmoth.NMXAGDC",
    "com.flmh.FLMHPlatform",
    "com.flmh.FLMHHybridPM",
    "io.github.rodgod-rr.IntelHybridCores",
)


def _loaded_kexts_fast() -> dict[str, tuple[str, str]] | None:
    """Query loaded kext versions & UUIDs via IOKit KextManagerCopyLoadedKextInfo (~1.5ms)."""
    if sys.platform != "darwin":
        return None
    try:
        iokit = ctypes.CDLL("/System/Library/Frameworks/IOKit.framework/IOKit")
        cf = ctypes.CDLL("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation")
        cf.CFStringCreateWithCString.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_uint32]
        cf.CFStringCreateWithCString.restype = ctypes.c_void_p
        cf.CFArrayCreate.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_void_p), ctypes.c_long, ctypes.c_void_p]
        cf.CFArrayCreate.restype = ctypes.c_void_p
        cf.CFPropertyListCreateData.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_long, ctypes.c_ulong, ctypes.c_void_p]
        cf.CFPropertyListCreateData.restype = ctypes.c_void_p
        cf.CFDataGetLength.argtypes = [ctypes.c_void_p]
        cf.CFDataGetLength.restype = ctypes.c_long
        cf.CFDataGetBytePtr.argtypes = [ctypes.c_void_p]
        cf.CFDataGetBytePtr.restype = ctypes.c_void_p
        cf.CFRelease.argtypes = [ctypes.c_void_p]
        iokit.KextManagerCopyLoadedKextInfo.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
        iokit.KextManagerCopyLoadedKextInfo.restype = ctypes.c_void_p
        array_cb = ctypes.c_void_p.in_dll(cf, "kCFTypeArrayCallBacks")

        def _cf_array(strings: tuple[str, ...]) -> ctypes.c_void_p:
            items = [cf.CFStringCreateWithCString(None, s.encode("utf-8"), 0x08000100) for s in strings]
            arr_t = ctypes.c_void_p * len(items)
            arr = cf.CFArrayCreate(None, arr_t(*items), len(items), ctypes.byref(array_cb))
            for it in items:
                if it:
                    cf.CFRelease(it)
            return arr

        bids = _cf_array(_TRACKED_KEXT_BUNDLES)
        keys = _cf_array(("CFBundleVersion", "OSBundleUUID"))
        info = iokit.KextManagerCopyLoadedKextInfo(bids, keys)
        if not info:
            cf.CFRelease(bids)
            cf.CFRelease(keys)
            return None
        data = cf.CFPropertyListCreateData(None, info, 200, 0, None)
        raw = ctypes.string_at(cf.CFDataGetBytePtr(data), cf.CFDataGetLength(data)) if data else b""
        for obj in (data, info, bids, keys):
            if obj:
                cf.CFRelease(obj)
        if not raw:
            return None
        parsed = plistlib.loads(raw)
        loaded_map: dict[str, tuple[str, str]] = {}
        for bid, meta in parsed.items():
            if not isinstance(meta, dict):
                continue
            ver = str(meta.get("CFBundleVersion") or "unknown")
            raw_u = meta.get("OSBundleUUID")
            uid = str(uuid.UUID(bytes=raw_u)).upper() if isinstance(raw_u, bytes) and len(raw_u) == 16 else "unknown"
            loaded_map[bid.split(".")[-1]] = (ver, uid)
        return loaded_map
    except Exception:
        return None


def _windowserver_images(paths: list[Path]) -> dict[Path, tuple[str, bool]]:
    """A plugin can match while its already mapped Vulkan library has changed on disk."""
    rc, pid_out = _capture(["pgrep", "-x", "WindowServer"], timeout=4)
    pid = pid_out.strip()
    if rc != 0 or not pid.isdigit():
        return dict.fromkeys(paths, ("unknown (WindowServer pid unavailable)", False))

    cmd = ["/usr/sbin/lsof", "-nP", "-a", "-p", pid, "-d", "txt", "-FfDin"]
    rc, lsof_out = _capture(cmd, timeout=6)
    if rc != 0 or "\nftxt\n" not in lsof_out:
        # WindowServer runs as another user. Only query its mapped files, and
        # never prompt for privileges or persist any other process paths.
        rc, lsof_out = _capture(["/usr/bin/sudo", "-n", *cmd], timeout=6)
    if rc != 0 or "\nftxt\n" not in lsof_out:
        return dict.fromkeys(paths, ("unverified (lsof restricted without root)", False))

    nodes = {str(path): set() for path in paths}
    for rec in lsof_out.split("\nftxt\n")[1:]:
        fields = {ln[0]: ln[1:] for ln in rec.splitlines() if ln}
        name = fields.get("n")
        if name not in nodes:
            continue
        dev_hex, ino = fields.get("D", ""), fields.get("i", "")
        if re.fullmatch(r"0x[0-9a-fA-F]+", dev_hex) and ino.isdigit():
            nodes[name].add(f"{int(dev_hex, 16)}:{ino}")
    return {path: _vnode_state(path, nodes[str(path)]) for path in paths}


def _vnode_state(path: Path, mapped_nodes: set[str]) -> tuple[str, bool]:
    try:
        st = path.stat()
        disk_node = f"{st.st_dev}:{st.st_ino}"
    except FileNotFoundError:
        if mapped_nodes:
            return "vnode-mismatch (mapped image missing on disk)", True
        return "disk-missing", False
    except OSError:
        return "disk-unreadable", False
    if not mapped_nodes:
        return "unverified (mapping not found)", False
    if len(mapped_nodes) == 1 and disk_node in mapped_nodes:
        return f"verified-vnode ({disk_node})", False
    return f"vnode-mismatch ({sorted(mapped_nodes)} != {disk_node})", True


def _collect_driver_uuids() -> list[dict[str, Any]]:
    disk_targets = {
        name: Path(f"/Library/Extensions/{name}.kext/Contents/MacOS/{name}")
        for name in (*_NATIVE_KEXTS, "IntelXeFB", "NMXAccel", "NMXAGDC")
    }
    user_images = {
        "XeMTLDriver.bundle": Path("/Library/GPUBundles/XeMTLDriver.bundle/Contents/MacOS/XeMTLDriver"),
        "NVMTLDriver.bundle": Path("/Library/GPUBundles/NVMTLDriver.bundle/Contents/MacOS/NVMTLDriver"),
        "libvulkan_intel.dylib": Path("/Library/GPUBundles/nvmtl/libvulkan_intel.dylib"),
    }

    with ThreadPoolExecutor(max_workers=6) as pool:
        fut_fast = pool.submit(_loaded_kexts_fast)
        fut_ws = pool.submit(_windowserver_images, list(user_images.values()))
        fut_uuids = {name: pool.submit(_disk_uuid, path) for name, path in {**disk_targets, **user_images}.items()}

        loaded_map = fut_fast.result()
        queried = loaded_map is not None
        if loaded_map is None:
            rc, km = _capture(["kmutil", "showloaded"], timeout=10)
            queried = False
            loaded_map = {}
            for line in km.splitlines() if rc == 0 else ():
                m = re.search(r"([A-Za-z0-9_.-]+)\s+\(([^)]+)\)\s+(" + UUID_RE.pattern + r")", line)
                if m:
                    queried = True
                    bundle_id, ver, uid = m.group(1), m.group(2), m.group(3).upper()
                    if bundle_id in _TRACKED_KEXT_BUNDLES:
                        loaded_map[bundle_id.split(".")[-1]] = (ver, uid)

        images = fut_ws.result()
        disk_uuids = {name: fut.result() for name, fut in fut_uuids.items()}

    platform_name = "FLMHPlatform" if "FLMHPlatform" in loaded_map else "FLMHHybridPM"
    targets = [
        *((name, binary, "/Library/Extensions") for name, binary in disk_targets.items()),
        ("IntelXe", None, "OC_ESP (boot KC)"),
        (platform_name, None, "OC_ESP (boot KC)"),
        ("IntelHybridCores", None, "OC_ESP (boot KC)"),
    ]
    rows: list[dict[str, Any]] = []
    for name, disk_path, location in targets:
        absent = "not-loaded" if queried else "unverified"
        ver, l_uid = loaded_map.get(name, (absent, absent))
        d_uid = disk_uuids[name] if disk_path else "efi-managed"
        drift = (
            disk_path is not None
            and name in loaded_map and l_uid != "unknown"
            and d_uid not in ("missing", "unreadable", "unknown")
            and l_uid != d_uid
        )
        rows.append({
            "component": name,
            "location": location,
            "loaded_version": ver,
            "loaded": name in loaded_map if queried else None,
            "loaded_uuid": l_uid,
            "disk_uuid": d_uid,
            "drift": drift,
        })

    for name, path in user_images.items():
        ws_state, ws_drift = images[path]
        rows.append({
            "component": name, "location": "/Library/GPUBundles", "process": "WindowServer",
            "loaded_version": "userspace", "loaded_uuid": ws_state, "disk_uuid": disk_uuids[name],
            "loaded": (True if ws_drift or ws_state.startswith("verified-vnode") else
                       False if ws_state in ("disk-missing", "unverified (mapping not found)") else None),
            "drift": ws_drift,
        })
    return rows


def graphics_identity(drivers):
    """Describe only observed Kext and WindowServer image identities."""
    native = {"XeGraphics", "XeFramebuffer", "XeMTLDriver.bundle"}
    legacy = {"IntelXe", "IntelXeFB", "NMXAccel", "NMXAGDC", "NVMTLDriver.bundle", "libvulkan_intel.dylib"}
    rows = {d["component"]: d for d in drivers if d["component"] in native | legacy}
    active = {name for name, row in rows.items() if row.get("loaded") is True}
    unknown = {name for name in native | legacy if rows.get(name, {}).get("loaded") is None}
    installed = {name for name in native if UUID_RE.fullmatch(rows.get(name, {}).get("disk_uuid", ""))}
    if active & native and active & legacy:
        state = "mixed"
    elif active & legacy:
        state = "legacy"
    elif active & native:
        complete = (native <= active and not unknown and "XeMTLDriver.bundle" in installed
                    and not any(rows[name]["drift"] for name in native)
                    and all(UUID_RE.fullmatch(rows[name]["loaded_uuid"]) for name in ("XeGraphics", "XeFramebuffer")))
        state = "native_mapped" if complete else "native_partial"
    else:
        state = "installed_only" if installed and not unknown else "unverified"
    return dict(state=state, active=sorted(active), unverified=sorted(unknown),
                native_on_disk=sorted(installed), signoff=False)


def _fb_ioreg_props() -> dict[str, Any]:
    for service in ("XeFramebuffer", "IntelXeFramebuffer"):
        rc, out = _capture(["ioreg", "-a", "-r", "-c", service, "-d", "1"], timeout=8)
        if rc or not out.startswith("<?xml"):
            continue
        try:
            items = plistlib.loads(out.encode("utf-8"))
        except Exception:
            continue
        if isinstance(items, list) and items and isinstance(items[0], dict):
            node = items[0]
            break
    else:
        return {}
    keys = (
        "IntelXeFBTile4Scanout",
        "IntelXeFBScanoutVersion",
        "IntelXeFBModes",
        "IntelXeFBGuard",
        "NVRMFlipWaitUs",
        "IOFBCurrentPixelClock",
        "IOFBCurrentPixelCount",
    )
    return {"service": service, **{k: node[k] for k in keys if k in node}}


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


def collect_telemetry() -> dict[str, Any]:
    """The live gate also uses this read-only subset, independently of its scores."""
    return hardware.telemetry(_sysctl_batch(hardware.KEYS))


def _cpu_power(
    sysctls: dict[str, str] | None = None,
    smc_pair: tuple[str | None, dict[str, Any]] | None = None,
) -> dict[str, Any]:
    raw, refresh = smc_pair if smc_pair is not None else _fresh_smc()
    hc_stat = sysctls.get("debug.hc_stat", "") if sysctls is not None else _sysctl("debug.hc_stat")
    flmhpm_pl = (
        sysctls.get("debug.flmhpm.msr_pl_info", "")
        if sysctls is not None
        else _sysctl("debug.flmhpm.msr_pl_info")
    )
    return {
        "hc_stat": hc_stat,
        "flmhpm_smc": raw or "",
        "smc_domains": smc_domains({"flmhpm.smc": raw}),
        "smc_refresh": refresh,
        "flmhpm_pl": flmhpm_pl,
    }


def collect_status() -> dict[str, Any]:
    with ThreadPoolExecutor(max_workers=10) as pool:
        fut_sw = pool.submit(_capture, ["sw_vers"])
        fut_sys = pool.submit(_sysctl_batch, _STATUS_SYSCTL_KEYS)
        fut_fb = pool.submit(_fb_ioreg_props)
        fut_repo_root = pool.submit(_git_summary, ROOT)
        fut_repo_xe = pool.submit(_git_summary, INTELXE_REPO)
        fut_repo_native = pool.submit(_git_summary, NATIVE_REPO)
        fut_repo_ref = pool.submit(_git_summary, ROOT / "Snapdragon-Hackintosh")
        fut_drivers = pool.submit(_collect_driver_uuids)
        fut_daemons = pool.submit(_daemon_cpu)
        fut_smc = pool.submit(_fresh_smc)

        _, sw = fut_sw.result()
        sc = fut_sys.result()
        fb_props = fut_fb.result()
        repos = {
            "monorepo": fut_repo_root.result(),
            "intelxe_mtl": fut_repo_xe.result(),
            "matebook14_native": fut_repo_native.result(),
            "snapdragon_ref": fut_repo_ref.result(),
        }
        drivers = fut_drivers.result()
        daemons = fut_daemons.result()
        smc_pair = fut_smc.result()

    pclk = fb_props.get("IOFBCurrentPixelClock")
    pcnt = fb_props.get("IOFBCurrentPixelCount")
    refresh_hz = round(float(pclk) / float(pcnt), 3) if pclk and pcnt else None

    return {
        "os": {
            "sw_vers": " | ".join(ln.strip() for ln in sw.splitlines() if ln.strip()),
            "cpu": sc.get("machdep.cpu.brand_string", ""),
            "mem_gb": round(int(sc.get("hw.memsize") or "0") / (1024 ** 3), 1),
            "sched": sc.get("kern.sched", ""),
            **{kind: int(sc[key]) if sc.get(key, "").isdigit() else None
               for kind, key in (("physical", "hw.physicalcpu"), ("logical", "hw.logicalcpu"), ("active", "hw.activecpu"))},
            "nperflevels": int(sc.get("hw.nperflevels") or "0"),
            "perf0_logical": int(sc.get("hw.perflevel0.logicalcpu") or "0"),
            "perf1_logical": int(sc.get("hw.perflevel1.logicalcpu") or "0"),
            "bootargs_policy": _sanitize_bootargs(sc.get("kern.bootargs", "")),
        },
        "repos": repos,
        "drivers": drivers,
        "graphics_identity": graphics_identity(drivers),
        "graphics_120hz": {
            "refresh_hz": refresh_hz,
            "fb_props": fb_props,
            "fb_pacing": sc.get("debug.intelxefb_pacing", ""),
            "fb_frame_trace": sc.get("debug.intelxefb_frame_trace_summary") or "unavailable (loaded kext predates IntelXeFrameTrace)",
            "fb_tile4_stats": sc.get("debug.intelxefb_tile4_stats") or "unavailable (loaded kext predates E2-K2)",
            "surfvram": sc.get("debug.intelxe.surfvram", ""),
            "surfvram_stats": sc.get("debug.intelxe.surfvram_stats", ""),
            "sensors": sc.get("debug.intelxe.sensors", ""),
            "disp_boost_stats": sc.get("debug.intelxe.disp_boost_stats", ""),
            "present_us": sc.get("debug.nmxaccel_present_us", ""),
            "present_window": sc.get("debug.nmxaccel_present_window") or "unavailable (loaded kext predates window ring)",
            "vbl_due": sc.get("debug.nmxaccel_vbl_due", ""),
            "vbl_nophase": sc.get("debug.nmxaccel_vbl_nophase", ""),
            "vbl_miss": sc.get("debug.nmxaccel_vbl_miss", ""),
        },
        "cpu_power": _cpu_power(sc, smc_pair),
        "telemetry": hardware.telemetry(sc),
        "daemons_cpu_pct": daemons,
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
    print(f"CPU topology: {os_info['physical']} cores, {os_info['logical']} threads, {os_info['active']} active (125H target 14/18)")
    identity = data["graphics_identity"]
    print(f"Graphics   : {identity['state']} | observed={', '.join(identity['active']) or 'none'} | identity only")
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
        flag = (" [DRIFT: WindowServer maps a different file]" if d.get("process") == "WindowServer"
                else " [DRIFT: kernel and disk UUIDs differ]") if d["drift"] else ""
        print(
            f"  {d['component']:<20} ver={d['loaded_version']:<10} "
            f"loaded={d['loaded_uuid']}  disk={d['disk_uuid']}{flag}"
        )

    g = data["graphics_120hz"]
    print("\n--- 120 Hz Display, FrameTrace, Zero-Copy (E1/E2) & GPU Pacing ---")
    print(f"  Framebuffer        : {g['fb_props'].get('service', 'unverified')} | {g['refresh_hz']} Hz")
    print(f"  Legacy counters    : IntelXeFBTile4Scanout={g['fb_props'].get('IntelXeFBTile4Scanout')}")
    print(f"  FrameTrace (R_flip): {g['fb_frame_trace']}")
    print(f"  Wave E1 surfvram   : mode={g['surfvram']} | {g['surfvram_stats']}")
    print(f"  Wave E2 DPT stats  : {g['fb_tile4_stats']}")
    print(f"  NMX present (us)   : {g['present_us']}")
    if "unavailable" not in g["present_window"]:
        print(f"  NMX rolling window : {g['present_window']}")
    print(f"  VBlank due/miss    : due={g['vbl_due']} | nophase={g['vbl_nophase']} | miss={g['vbl_miss']}")
    print(f"  GPU SLPC sensors   : {g['sensors']}")

    print("\n--- UMA, Flip Retirement, Idle & Panel Power ---")
    for line in hardware.summary_lines(data["telemetry"]):
        print("  " + line)

    cp = data["cpu_power"]
    print("\n--- Hybrid CPU, Thermal/SMC & Daemon Hygiene ---")
    print(f"  IntelHybridCores   : {cp['hc_stat'] or 'n/a'}")
    print(f"  FLMHPlatform PL    : {cp['flmhpm_pl'] or 'n/a'}")
    sensors = " ".join(
        f"{key}={d['value']}@{d['age_ms']}ms" if d["status"] == "valid" else f"{key}={d['status']}"
        for key, d in cp["smc_domains"].items()
    )
    print(f"  FLMHPlatform SMC   : {sensors} (°C, mW, rpm)")
    daemons = ", ".join(f"{k}={v}%" for k, v in data["daemons_cpu_pct"].items())
    print(f"  Daemon CPU         : {daemons}")
    return 0
