"""Local observations only. No hardware settings or persistent test files."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import fcntl
import json
import math
import os
from pathlib import Path
import plistlib
import random
import re
import subprocess
import sys
import tempfile
import time

TOOLS = Path(__file__).resolve().parents[1]
if str(TOOLS) not in sys.path:
    sys.path.insert(0, str(TOOLS))

import probe_manifest as probes
from smc_snapshot import fresh_snapshot, smc_domains

_PHY_MAP = {
    1: "802.11a", 2: "802.11b", 3: "802.11g", 4: "802.11n",
    5: "802.11ac", 6: "802.11ax", 7: "802.11be",
}
_BAND_MAP = {1: "2GHz", 2: "5GHz", 3: "6GHz"}
_WIDTH_MAP = {1: "20MHz", 2: "40MHz", 3: "80MHz", 4: "160MHz"}
_COREWLAN_JS = (
    'ObjC.import("CoreWLAN");'
    'var bt_present = false, bt_power = null;'
    'try {'
    '  ObjC.import("IOBluetooth");'
    '  var c = $.IOBluetoothHostController.defaultController;'
    '  if (c && !c.isNil()) { bt_present = true; bt_power = Number(c.powerState); }'
    '} catch (e) {}'
    'var i = $.CWWiFiClient.sharedWiFiClient.interface;'
    'if (!i || i.isNil()) { JSON.stringify({present:false, bt_present:bt_present, bt_power:bt_power}); } else {'
    'var ch = i.wlanChannel;'
    'JSON.stringify({'
    'present:true,'
    'bt_present:bt_present,'
    'bt_power:bt_power,'
    'name: ObjC.unwrap(i.interfaceName),'
    'power: !!i.powerOn,'
    'rssi: Number(i.rssiValue),'
    'rate: Number(i.transmitRate),'
    'phy: Number(i.activePHYMode),'
    'ch_num: ch && !ch.isNil() ? Number(ch.channelNumber) : null,'
    'ch_band: ch && !ch.isNil() ? Number(ch.channelBand) : null,'
    'ch_width: ch && !ch.isNil() ? Number(ch.channelWidth) : null'
    '}); }'
)


def build(key, directory):
    src = TOOLS / probes.source_path(key)
    try:
        from hacktion_lib.probes import _cached_native_probe, default_probe_cache_dir
        rc, exe = _cached_native_probe(src, default_probe_cache_dir())
        if rc != 0:
            raise subprocess.CalledProcessError(rc, probes.compile_command(src, exe))
        return exe
    except ImportError:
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


def _walk_ioreg_dicts(node):
    if isinstance(node, dict):
        yield node
        for child in node.get("IORegistryEntryChildren", ()):
            yield from _walk_ioreg_dicts(child)
    elif isinstance(node, list):
        for item in node:
            yield from _walk_ioreg_dicts(item)


def _root_disk_smart_status():
    raw = command("diskutil", "info", "-plist", "/")
    if not raw or not raw.startswith("<?xml"):
        return None
    try:
        info = plistlib.loads(raw.encode("utf-8"))
    except Exception:
        return None
    status = info.get("SMARTStatus") if isinstance(info, dict) else None
    return status.strip() if isinstance(status, str) and status.strip() else None


def nvme():
    raw = command("ioreg", "-r", "-c", "IONVMeBlockStorageDevice", "-a")
    if raw.startswith("<?xml"):
        try:
            items = plistlib.loads(raw.encode("utf-8"))
        except Exception:
            items = []
        nodes = [n for n in _walk_ioreg_dicts(items) if n.get("IOObjectClass") == "IONVMeBlockStorageDevice"]
        smart_health = _root_disk_smart_status() if len(nodes) == 1 else None
        rows = []
        for node in nodes:
            row = {}
            model = node.get("Model Number")
            if isinstance(model, str) and model.strip():
                row["device_model"] = model.strip()
            rev = node.get("Firmware Revision")
            if isinstance(rev, str) and rev.strip():
                row["device_revision"] = rev.strip()
            if "SMART Capable" in node:
                capable = bool(node.get("SMART Capable"))
                row["smart_capable"] = capable
                if not capable:
                    row["smart_status"] = "Not Supported"
                elif smart_health:
                    row["smart_status"] = smart_health
            if "TRIM Support" in node:
                row["spnvme_trim_support"] = "Yes" if node.get("TRIM Support") else "No"
            if row:
                rows.append(row)
        if rows:
            return enumeration(rows)
    keys = ("device_model", "device_revision", "smart_status", "spnvme_linkspeed",
            "spnvme_linkwidth", "spnvme_trim_support")
    return enumeration([{k: d[k] for k in keys if k in d}
                        for bus in profile("NVMe") for d in bus.get("_items", [])])


def _corewlan_snapshot():
    raw = command("osascript", "-l", "JavaScript", "-e", _COREWLAN_JS)
    if not raw:
        return None
    data = json.loads(raw)
    return data if isinstance(data, dict) else None


def _wifi_from_corewlan(cw):
    if not cw or not cw.get("present"):
        return None
    connected = isinstance(cw.get("rssi"), (int, float)) and -127 <= cw["rssi"] < 0
    status = "spairport_status_connected" if connected else (
        "spairport_status_not_associated" if cw.get("power") else "spairport_status_off"
    )
    phy = _PHY_MAP.get(cw.get("phy"))
    rate = cw.get("rate")
    ch_num = cw.get("ch_num")
    channel = None
    if ch_num:
        parts = [p for p in (_BAND_MAP.get(cw.get("ch_band")), _WIDTH_MAP.get(cw.get("ch_width"))) if p]
        channel = f"{ch_num} ({', '.join(parts)})" if parts else str(ch_num)
    return enumeration([dict(status=status, phy=phy, rate_mbps=rate, channel=channel)])


def wifi(cw=None):
    snap = cw if cw is not None else _corewlan_snapshot()
    fast = _wifi_from_corewlan(snap)
    if fast is not None:
        return fast
    rows = []
    for bus in profile("AirPort"):
        for interface in bus.get("spairport_airport_interfaces", []):
            net = interface.get("spairport_current_network_information", {})
            rows.append(dict(status=interface.get("spairport_status_information"),
                             phy=net.get("spairport_network_phymode"),
                             rate_mbps=net.get("spairport_network_rate"),
                             channel=net.get("spairport_network_channel")))
    return enumeration(rows)


def rssi(cw=None):
    if cw is not None:
        raw_val = cw.get("rssi") if cw.get("present") else None
        if raw_val is None:
            return dict(evidence_mode="unverified", reason="no valid default Wi-Fi RSSI")
        value = int(raw_val)
    else:
        value = int(command("osascript", "-l", "JavaScript", "-e",
                            'ObjC.import("CoreWLAN"); $.CWWiFiClient.sharedWiFiClient.interface.rssiValue'))
    if not -127 <= value < 0:
        return dict(evidence_mode="unverified", reason="no valid default Wi-Fi RSSI")
    return dict(evidence_mode="observed_auto", dbm=value)


def usb_c():
    ports = command("ioreg", "-r", "-c", "AppleUSBHostPort", "-d1", "-l", "-w0")
    return enumeration([part.split()[0] for part in ports.split("+-o ")[1:]
                        if re.search(r'"UsbConnector" = (8|9|10)\b', part)])


def hid(tree=None):
    if tree is None:
        tree = command("ioreg", "-p", "IOService", "-w0")
    classes = set(re.findall(r"<class ([^,]+),", tree))
    return {name: enumeration(sorted(c for c in classes if name in c.lower()))
            for name in ("keyboard", "trackpad")}


def _bluetooth(cw=None):
    if isinstance(cw, dict) and cw.get("bt_present") and cw.get("bt_power") in (0, 1):
        return enumeration(["attrib_on" if cw["bt_power"] == 1 else "attrib_off"])
    return enumeration([
        b["controller_properties"]["controller_state"] for b in profile("Bluetooth")
        if b.get("controller_properties", {}).get("controller_state")
    ])


def _camera(tree=None):
    if tree:
        cams = sorted(set(re.findall(r"\+-o ([^@\n]*Camera[^@\n]*)@", tree, re.I)))
        if cams:
            return enumeration(cams)
    return enumeration([c["_name"] for c in profile("Camera") if c.get("_name")])


def _thunderbolt(tree=None):
    if tree:
        if "IOThunderboltController" not in tree and "Thunderbolt" not in tree:
            return enumeration([])
    return enumeration([b["_name"] for b in profile("Thunderbolt") if b.get("_name")])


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


def system_cts(quick, *, include_compute=True):
    with ThreadPoolExecutor(max_workers=8) as pool:
        fut_tree = pool.submit(lambda: collect(lambda: command("ioreg", "-p", "IOService", "-w0")))
        fut_cw = pool.submit(lambda: collect(_corewlan_snapshot))
        fut_storage = pool.submit(lambda: collect(lambda: storage(quick)))
        fut_nvme = pool.submit(lambda: collect(nvme))
        fut_usbc = pool.submit(lambda: collect(usb_c))
        fut_power = pool.submit(lambda: collect(power))
        fut_battery = pool.submit(lambda: collect(battery))
        fut_compute = (
            pool.submit(lambda: collect(lambda: compute(quick)))
            if include_compute
            else None
        )

        tree_res = fut_tree.result()
        tree = tree_res if isinstance(tree_res, str) else ""
        cw_res = fut_cw.result()
        cw = cw_res if isinstance(cw_res, dict) and "evidence_mode" not in cw_res else None
        cw_err = cw_res if isinstance(cw_res, dict) and "evidence_mode" in cw_res else None

        fut_bt = pool.submit(lambda: collect(lambda: _bluetooth(cw)))
        fut_cam = pool.submit(lambda: collect(lambda: _camera(tree)))
        fut_tb = pool.submit(lambda: collect(lambda: _thunderbolt(tree)))

        disk = fut_storage.result()
        disk["nvme"] = fut_nvme.result()

        wifi_res = cw_err if cw_err is not None else collect(lambda: wifi(cw))
        rssi_res = cw_err if cw_err is not None else collect(lambda: rssi(cw))
        network = dict(wifi=wifi_res, default_rssi=rssi_res, bluetooth=fut_bt.result())

        inputs = (
            dict(keyboard=tree_res, trackpad=tree_res)
            if isinstance(tree_res, dict) and "evidence_mode" in tree_res
            else collect(lambda: hid(tree))
        )
        if "evidence_mode" in inputs:
            inputs = dict(keyboard=inputs, trackpad=inputs)
        devices = dict(
            usb_c=fut_usbc.result(),
            camera=fut_cam.result(),
            thunderbolt=fut_tb.result(),
            **inputs,
        )
        for group in (network, devices):
            modes = {v["evidence_mode"] for v in group.values() if isinstance(v, dict)}
            group["evidence_mode"] = ("failed" if "failed" in modes else
                                      "enumeration_only" if "enumeration_only" in modes else "unverified")
        network["cts_v_required"] = ["wireless throughput", "roaming", "Bluetooth audio coexistence"]
        devices["cts_v_required"] = ["USB-C/Thunderbolt hotplug", "camera capture", "multitouch gestures",
                                     "keyboard input", "microphone array"]
        thermal = fut_power.result()
        thermal.update(battery=fut_battery.result(), cts_v_required=["idle power", "thermal soak", "overnight S0ix/wake"])
        compute_res = (
            fut_compute.result()
            if fut_compute is not None
            else dict(evidence_mode="unverified", reason="skipped in --fast mode")
        )
    return dict(compute=compute_res, storage=disk, network=network,
                peripherals=devices, power_thermal=thermal)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--quick", action="store_true")
    parser.add_argument("--fast", action="store_true", help="Skip 3s Vision GPU inference for sub-second hardware CTS snapshot")
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args()
    print(json.dumps(dict(system_cts=system_cts(args.quick or args.fast, include_compute=not args.fast)),
                     indent=None if args.json else 2))
