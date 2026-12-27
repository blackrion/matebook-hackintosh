# SPDX-License-Identifier: MIT
"""Portable, silent macOS inventory. Never start a stream or request privileges."""
import argparse
import ctypes as ct
from datetime import datetime, timezone
import json
from pathlib import Path
import platform
import re
import subprocess
import sys
import tempfile
import time

if __package__:
    from .baseline import validate
else:
    from baseline import validate

ROOT = Path(__file__).resolve().parent.parent.parent


def default_hal():
    """AudioHardware.h selectors. Query default endpoints without creating IOProcs."""
    try:
        hal = ct.CDLL("/System/Library/Frameworks/CoreAudio.framework/CoreAudio")
        read = hal.AudioObjectGetPropertyData
        size_of = hal.AudioObjectGetPropertyDataSize
    except (AttributeError, OSError):
        return None
    uint = ct.c_uint32
    read.argtypes = [uint, ct.POINTER(uint), uint, ct.c_void_p, ct.POINTER(uint), ct.c_void_p]
    read.restype = ct.c_int32
    size_of.argtypes = read.argtypes[:-1]
    size_of.restype = ct.c_int32

    def ranges(device, key):
        address = (uint * 3)(int.from_bytes(key, "big"), int.from_bytes(b"glob", "big"), 0)
        size = uint()
        pair = ct.c_double * 2
        if size_of(device, address, 0, None, ct.byref(size)) or not 0 < size.value <= 65536:
            return None
        if size.value % ct.sizeof(pair):
            return None
        values = (pair * (size.value // ct.sizeof(pair)))()
        if read(device, address, 0, None, ct.byref(size), values) or size.value != ct.sizeof(values):
            return None
        return [dict(minimum=lo, maximum=hi) for lo, hi in values]

    def prop(device, key, scope=b"glob", kind=uint):
        address = (uint * 3)(int.from_bytes(key, "big"), int.from_bytes(scope, "big"), 0)
        value = kind()
        size = uint(ct.sizeof(value))
        if read(device, address, 0, None, ct.byref(size), ct.byref(value)) == 0:
            return value.value
        return None

    rows = []
    for direction, key, scope in (("input", b"dIn ", b"inpt"), ("output", b"dOut", b"outp")):
        device = prop(1, key)
        if device:
            rows.append(dict(direction=direction, sample_hz=prop(device, b"nsrt", kind=ct.c_double),
                             buffer_frames=prop(device, b"fsiz"), running_any=prop(device, b"gone"),
                             buffer_ranges_frames=ranges(device, b"fsz#"),
                             sample_ranges_hz=ranges(device, b"nsr#"),
                             safety_frames=prop(device, b"saft", scope),
                             latency_frames=prop(device, b"ltnc", scope)))
    return rows or None


def topology(text):
    stack, rows = [], []
    current = None
    for line in text.splitlines():
        node = re.match(r"([ |]*)\+-o (.*?)  <class ([^,]+),", line)
        if node:
            depth = len(node[1]) // 2
            stack[depth:] = [node[2]]
            cls = node[3]
            current = None
            if re.search(r"IOPCIDevice|Thunderbolt|USB4|UCSI|TypeC|USB.*Port", cls, re.I):
                current = dict(path="/".join(stack), driver=cls, connector=None)
                rows.append(current)
        elif current is not None:
            port = re.match(r'^[ |]*"UsbConnector" = (\d+)$', line)
            if port:
                current["connector"] = int(port[1])
    return rows if stack else None


def battery(text):
    fields = dict(re.findall(r'^\s*"(CycleCount|AppleRawMaxCapacity|DesignCapacity|IsCharging|ExternalConnected)" = (Yes|No|\d+)$',
                             text, re.M))
    if not fields:
        return None
    full, design = (int(fields.get(key, 0)) for key in ("AppleRawMaxCapacity", "DesignCapacity"))
    flags = {"Yes": True, "No": False}
    return dict(cycles=int(fields["CycleCount"]) if "CycleCount" in fields else None,
                charging=flags.get(fields.get("IsCharging")), external=flags.get(fields.get("ExternalConnected")),
                raw_full=full or None, design=design or None,
                health_pct=round(100*full/design, 2) if full and design else None)


def kexts(text):
    rows = []
    for line in text.splitlines():
        fields = line.split()
        if not fields or not fields[0].isdigit():
            continue
        if len(fields) < 7 or not fields[6].startswith("("):
            return None
        uuid = fields[7] if len(fields) > 7 else ""
        rows.append(dict(bundle=fields[5], uuid=uuid if re.fullmatch(
            r"[\da-fA-F]{8}(?:-[\da-fA-F]{4}){3}-[\da-fA-F]{12}", uuid) else None))
    return sorted(rows, key=lambda row: row["bundle"]) or None


def interfaces(text):
    rows = []
    for match in re.finditer(r"^(\w+):[^\n]*(?:\n[ \t]+[^\n]*)*", text, re.M):
        fields = dict(re.findall(r"(?:^|\s)(media|status): ([^\n]+)", match[0]))
        if not fields:
            continue
        speed = re.search(r"(\d+(?:\.\d+)?)(G?)base", fields.get("media", ""), re.I)
        rows.append(dict(name=match[1], media=fields.get("media"), status=fields.get("status"),
                         mbps=float(speed[1]) * (1000 if speed[2] else 1) if speed else None))
    return rows or None


def displays(report):
    rows = []
    for gpu in report.get("SPDisplaysDataType", []):
        for d in gpu.get("spdisplays_ndrvs", []):
            mode = d.get("spdisplays_resolution") or d.get("_spdisplays_resolution")
            hz = re.search(r"(\d+(?:[.,]\d+)?)\s*Hz", mode or "", re.I)
            rows.append(dict(mode=mode, pixels=d.get("spdisplays_pixelresolution") or
                             d.get("_spdisplays_pixels"), depth=d.get("spdisplays_depth"),
                             refresh_hz=float(hz[1].replace(",", ".")) if hz else None))
    return rows or None


def wifi(report):
    for group in report.get("SPAirPortDataType", []):
        for nic in group.get("spairport_airport_interfaces", []):
            rate = nic.get("spairport_current_network_information", {}).get("spairport_network_rate")
            if rate is not None and str(rate).isdigit():
                return int(rate)
    return None


def response_bench():
    with tempfile.TemporaryDirectory(dir="/tmp") as tmp:
        exe = Path(tmp)/"response"
        subprocess.run(["/usr/bin/clang", "-O2", "-std=c11", "-Wall", "-Wextra", "-Werror",
                        Path(__file__).with_name("response.c"), "-o", exe], check=True, timeout=30)
        data = json.loads(subprocess.check_output([exe], timeout=30))
    data["scheduler"] = subprocess.check_output(
        ["/usr/sbin/sysctl", "-n", "kern.sched"], text=True, timeout=5).strip()
    return data


class Probe:
    def __init__(self, root=ROOT):
        self.errors = []
        self.root = root
        self.local = (root / "hacktion").is_file() and (root / "matebook14-native/tools/hacktion_lib/counters.py").is_file()

    def run(self, *args, **kwargs):
        try:
            return subprocess.check_output(args, stderr=subprocess.DEVNULL, text=True,
                                           errors="replace", timeout=60, **kwargs).strip()
        except (OSError, subprocess.SubprocessError) as exc:
            self.errors.append(" ".join(args[:2]) + " " + type(exc).__name__)
            return ""

    def report(self, *types):
        try:
            return json.loads(self.run("system_profiler", "-json", *types))
        except ValueError:
            self.errors.append("invalid report " + ",".join(types))
            return {}

    def counters(self):
        if not self.local:
            return None
        # Run only the pure parser. The general collector also invokes privileged helpers.
        raw = self.run(sys.executable, "-B", "-Werror", "-c", """
from hacktion_lib import counters as c
import json, subprocess
keys = c._COUNTER_SYSCTL_KEYS
raw = subprocess.check_output(["/usr/sbin/sysctl", "-i", *keys], text=True, timeout=5)
print(json.dumps(c.parse_counters(c.parse_sysctl_batch_output(raw, keys))))
""", cwd=self.root/"matebook14-native/tools")
        return raw or None

    def snapshot(self):
        raw = self.counters()
        try:
            data = json.loads(raw or "{}")
        except ValueError:
            self.errors.append("invalid counters")
            data = {}
        result = dict(raw=raw, boot=self.run("sysctl", "-n", "kern.bootsessionuuid") or None,
                      loadavg=self.run("sysctl", "-n", "vm.loadavg") or None)
        for group, names in (
            ("display_120hz", "vbl_miss vbl_checked"),
            ("color_panel", "color_unhandled bpc bpc10_active psr2_ready fbc"),
            ("gpu_sync", "fallback_wakeups missed_irq"),
            ("power_cstate", "pc2 pc3 pc6 pc7 pc8 pc9 pc10 p_pkg_mw"),
        ):
            for name in names.split():
                result[name] = data.get(group, {}).get(name)
        return result

    def collect(self, workload, response=False):
        date = datetime.now(timezone.utc).isoformat()
        t0 = time.monotonic()
        start = self.snapshot()
        report = self.report("SPDisplaysDataType", "SPAudioDataType")
        audio = [dict(name=d.get("_name"), sample_hz=d.get("coreaudio_device_srate"),
                      inputs=d.get("coreaudio_device_input"), outputs=d.get("coreaudio_device_output"))
                 for group in report.get("SPAudioDataType", []) for d in group.get("_items", [])]
        assertions = self.run("pmset", "-g", "assertions").split("Listed by owning process")[0]
        counts = {key: int(value) for key, value in re.findall(r"^\s*(\w+)\s+(\d+)\s*$", assertions, re.M)}
        source = self.run("pmset", "-g", "batt").partition("\n")[0]
        sha = status = None
        if self.local and (self.root / ".git").exists():
            git = ("git", "--no-optional-locks", "-C", str(self.root))
            sha = self.run(*git, "rev-parse", "HEAD") or None
            if sha:
                before = len(self.errors)
                status = self.run(*git, "status", "--porcelain", "--ignore-submodules=all")
                if len(self.errors) != before:
                    status = None
        env = dict(date=date, model=self.run("sysctl", "-n", "hw.model") or None,
                   arch=platform.machine(), macos=self.run("sw_vers", "-productVersion") or None,
                   build=self.run("sw_vers", "-buildVersion") or None, power=source or None,
                   workload=workload)
        data = dict(schema_version=1, environment=env, start=start, errors=self.errors,
                    identity=dict(git_sha=sha, worktree_status=status, kexts=kexts(self.run("kextstat"))),
                    displays=displays(report), audio=audio or None, default_hal=default_hal(),
                    topology=topology(self.run("ioreg", "-p", "IOService", "-w0", "-k", "UsbConnector")),
                    battery=battery(self.run("ioreg", "-r", "-c", "AppleSmartBattery", "-d1", "-l")),
                    power=dict(policy=self.run("pmset", "-g", "custom") or None, assertions=counts or None),
                    network=dict(interfaces=interfaces(self.run("ifconfig", "-a")),
                                 wifi_tx_mbps=wifi(self.report("SPAirPortDataType"))))
        if response:
            data["response_bench"] = response_bench()
        data["end"] = self.snapshot()
        env["duration_s"] = round(time.monotonic() - t0, 3)
        if not start["boot"] or start["boot"] != data["end"]["boot"]:
            self.errors.append("unverified boot window")
        validate(data)
        return data


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--workload", default="inventory")
    parser.add_argument("--counters-only", action="store_true")
    parser.add_argument("--response-bench", action="store_true")
    parser.add_argument("--audio-bench", type=Path)
    args = parser.parse_args()
    probe = Probe()
    if args.counters_only:
        raw = probe.counters()
        if not raw:
            sys.exit("local counters unavailable")
        print(raw)
    else:
        result = probe.collect(args.workload, args.response_bench)
        if args.audio_bench:
            result["audio_bench"] = json.loads(args.audio_bench.read_text())
            validate(result)
        print(json.dumps(result, ensure_ascii=False, indent=2))
