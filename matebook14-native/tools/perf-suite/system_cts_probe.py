"""Local observations only. No hardware settings or persistent test files."""
import argparse
import fcntl
import json
import math
import os
from pathlib import Path
import random
import re
import subprocess
import tempfile
import time

import probe_manifest as probes
from smc_snapshot import fresh_snapshot, smc_domains


def build(key, directory):
    src = Path(__file__).resolve().parents[1] / probes.source_path(key)
    exe = Path(directory) / probes.product(src)
    subprocess.run(probes.compile_command(src, exe), check=True, timeout=60)
    return exe


def command(*args):
    return subprocess.check_output(args, text=True, timeout=30).strip()


def collect(fn):
    try:
        return fn()
    except (FileNotFoundError, subprocess.TimeoutExpired, NotImplementedError) as exc:
        return dict(evidence_mode="unverified", reason=str(exc))
    except (OSError, ValueError, subprocess.CalledProcessError, KeyError, TypeError) as exc:
        return dict(evidence_mode="failed", reason=str(exc))


def compute(quick):
    with tempfile.TemporaryDirectory() as tmp:
        exe = build("compute", tmp)
        p = subprocess.run([exe, "--json", *(["--quick"] if quick else [])],
                           stdout=subprocess.PIPE, text=True, timeout=90)
        if not p.stdout:
            raise ValueError(f"compute probe exited {p.returncode} without data")
        row = json.loads(p.stdout)
        mode = {"observed": "observed_auto", "failed": "failed",
                "unverified": "unverified"}[row["status"]]
        if mode == "observed_auto" and (p.returncode or not row.get("device") or
                any(row[k]["status"] != "observed" for k in ("matrix", "blur", "vision"))):
            raise ValueError("inconsistent compute result")
        return dict(evidence_mode=mode, **row)


def uncached(fd):
    if not hasattr(fcntl, "F_NOCACHE"):
        raise NotImplementedError("F_NOCACHE unavailable")
    fcntl.fcntl(fd, fcntl.F_NOCACHE, 1)


def storage(quick):
    size, count = (16, 128) if quick else (128, 1024)
    block = os.urandom(1024 * 1024)
    with tempfile.TemporaryDirectory() as tmp, open(Path(tmp)/"io", "w+b", buffering=0) as f:
        uncached(f.fileno())
        start = time.monotonic()
        for _ in range(size):
            if f.write(block) != len(block):
                raise OSError("short write")
        os.fsync(f.fileno())
        written = time.monotonic() - start
        f.seek(0)
        start = time.monotonic()
        for _ in range(size):
            if f.read(len(block)) != block:
                raise OSError("sequential read mismatch")
        read = time.monotonic() - start
        latencies = []
        for offset in random.Random(42).sample(range(size*256), count):
            start = time.monotonic_ns()
            data = os.pread(f.fileno(), 4096, offset*4096)
            latencies.append((time.monotonic_ns()-start)/1000)
            pos = (offset % 256)*4096
            if data != block[pos:pos+4096]:
                raise OSError("random read mismatch")
    return dict(evidence_mode="observed_auto", size_mib=size, samples=count,
                write_mib_s=size/written, read_mib_s=size/read,
                random_4k_p99_us=sorted(latencies)[math.ceil(.99*count)-1])


def profile(kind):
    key = f"SP{kind}DataType"
    return json.loads(command("system_profiler", "-json", key)).get(key, [])


def enumeration(values):
    return dict(evidence_mode="enumeration_only" if values else "unverified", values=values)


def nvme():
    keys = ("device_model", "device_revision", "smart_status", "spnvme_linkspeed",
            "spnvme_linkwidth", "spnvme_trim_support")
    return enumeration([{k: d[k] for k in keys if k in d}
                        for bus in profile("NVMe") for d in bus.get("_items", [])])


def wifi():
    rows = []
    for bus in profile("AirPort"):
        for interface in bus.get("spairport_airport_interfaces", []):
            net = interface.get("spairport_current_network_information", {})
            rows.append(dict(status=interface.get("spairport_status_information"),
                             phy=net.get("spairport_network_phymode"),
                             rate_mbps=net.get("spairport_network_rate"),
                             channel=net.get("spairport_network_channel")))
    return enumeration(rows)


def rssi():
    value = int(command("osascript", "-l", "JavaScript", "-e",
                        'ObjC.import("CoreWLAN"); $.CWWiFiClient.sharedWiFiClient.interface.rssiValue'))
    if not -127 <= value < 0:
        return dict(evidence_mode="unverified", reason="no valid default Wi-Fi RSSI")
    return dict(evidence_mode="observed_auto", dbm=value)


def usb_c():
    ports = command("ioreg", "-r", "-c", "AppleUSBHostPort", "-d1", "-l", "-w0")
    return enumeration([part.split()[0] for part in ports.split("+-o ")[1:]
                        if re.search(r'"UsbConnector" = (8|9|10)\b', part)])


def hid():
    tree = command("ioreg", "-p", "IOService", "-w0")
    classes = set(re.findall(r"<class ([^,]+),", tree))
    return {name: enumeration(sorted(c for c in classes if name in c.lower()))
            for name in ("keyboard", "trackpad")}


def power():
    raw, info = fresh_snapshot()
    domains = smc_domains({"flmhpm.smc": raw})
    states = {v["status"] for v in domains.values()}
    mode = "failed" if "failed" in states else "observed_auto" if states == {"valid"} else "unverified"
    return dict(evidence_mode=mode, domains=domains, sampling=info)


def battery():
    text = command("pmset", "-g", "batt")
    match = re.search(r"(\d+%[^;]*;[^;]+)", text)
    return (dict(evidence_mode="observed_auto", state=match[1]) if match else
            dict(evidence_mode="unverified", reason="battery state unavailable"))


def system_cts(quick):
    disk = collect(lambda: storage(quick))
    disk["nvme"] = collect(nvme)
    network = dict(wifi=collect(wifi), default_rssi=collect(rssi),
                   bluetooth=collect(lambda: enumeration([
                       b["controller_properties"]["controller_state"] for b in profile("Bluetooth")
                       if b.get("controller_properties", {}).get("controller_state")])))
    inputs = collect(hid)
    if "evidence_mode" in inputs:
        inputs = dict(keyboard=inputs, trackpad=inputs)
    devices = dict(usb_c=collect(usb_c), camera=collect(lambda: enumeration(
        [c["_name"] for c in profile("Camera") if c.get("_name")])),
        thunderbolt=collect(lambda: enumeration([b["_name"] for b in profile("Thunderbolt")
                                                 if b.get("_name")])), **inputs)
    for group in (network, devices):
        modes = {v["evidence_mode"] for v in group.values() if isinstance(v, dict)}
        group["evidence_mode"] = ("failed" if "failed" in modes else
                                  "enumeration_only" if "enumeration_only" in modes else "unverified")
    network["cts_v_required"] = ["wireless throughput", "roaming", "Bluetooth audio coexistence"]
    devices["cts_v_required"] = ["USB-C/Thunderbolt hotplug", "camera capture", "multitouch gestures",
                                 "keyboard input", "microphone array"]
    thermal = collect(power)
    thermal.update(battery=collect(battery), cts_v_required=["idle power", "thermal soak", "overnight S0ix/wake"])
    return dict(compute=collect(lambda: compute(quick)), storage=disk, network=network,
                peripherals=devices, power_thermal=thermal)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--quick", action="store_true")
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args()
    print(json.dumps(dict(system_cts=system_cts(args.quick)), indent=None if args.json else 2))
