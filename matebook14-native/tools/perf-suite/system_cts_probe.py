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

sys.path.insert(0, str(TOOLS.parent / "drivers/integrations/sleep-lab"))
from evidence import sn740_verified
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


def _collector(name, source, evidence_mode, **extra):
    return dict(collector=f"system_cts_probe.{name}", source=source,
                evidence_mode=evidence_mode, **extra)


def _finite(value):
    return type(value) in (int, float) and math.isfinite(value)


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
        return _collector("compute", "mps_vision_probe", mode, **row)


def _run_vt(exe, metal_first):
    args = [exe, "--metal-first", "--json"] if metal_first else [exe, "--json"]
    p = subprocess.run(args, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=60)
    if not p.stdout.strip():
        raise ValueError(f"vt_roundtrip exited {p.returncode} without data")
    row = json.loads(p.stdout)
    if not isinstance(row, dict):
        raise ValueError("invalid vt_roundtrip payload")
    return p.returncode, row


def _video_path(row, bootstrap):
    """Validate one new-process round trip, including old reports without rc."""
    if row is None:
        return "unverified", f"{bootstrap}: no measurement"
    if not isinstance(row, dict):
        return "failed", f"{bootstrap}: malformed video result"
    error = row.get("osstatus", 0)
    rc = row.get("rc", 0)
    if type(error) is not int or type(rc) is not int or error or rc or row.get("status") == "failed":
        return "failed", f"{bootstrap}: {row.get('reason', 'VT probe failed')} (OSStatus {error}, exit {rc})"
    if row.get("status") == "unverified":
        return "unverified", f"{bootstrap}: {row.get('reason', 'no measurement')}"
    init = row.get("metal_init_ms")
    device = row.get("metal_device")
    if (row.get("status") != "observed" or row.get("bootstrap") != bootstrap
            or row.get("hardware_encode") is not True or row.get("hardware_decode") is not True
            or type(row.get("frames")) is not int or row["frames"] < 24
            or not all(_finite(row.get(k)) and row[k] > 0 for k in
                       ("encode_fps", "decode_fps", "first_frame_ms", "startup_to_first_frame_ms"))
            or not _finite(init) or init < 0
            or row["startup_to_first_frame_ms"] < init + row["first_frame_ms"] - 1e-6
            or (bootstrap == "metal-first" and (not isinstance(device, str) or not device.strip()))
            or (bootstrap == "direct" and (device is not None or init != 0))):
        return "failed", f"{bootstrap}: inconsistent VideoToolbox hardware result"
    return "observed_auto", f"{bootstrap}: hardware round trip observed"


def video_evidence(row):
    """Both launch orders are required. Re-evaluate imported and live observations alike."""
    if row.get("evidence_mode") == "failed":
        return "failed", row.get("reason") or "VideoToolbox probe failed"
    if row.get("bootstrap") == "direct" and row.get("source") == "vt_roundtrip":
        # A historical direct-only capture cannot establish Metal startup.
        mode, reason = _video_path(row, "direct")
        return ("unverified", "missing Metal startup") if mode == "observed_auto" else (mode, reason)
    if row.get("source") != "vt_roundtrip --metal-first":
        return "failed", "invalid VideoToolbox source"
    results = [_video_path(row.get("direct"), "direct"), _video_path(row, "metal-first")]
    for state in ("failed", "unverified"):
        reasons = [msg for mode, msg in results if mode == state]
        if reasons:
            return state, " / ".join(reasons)
    return "observed_auto", "hardware H.264 round trips observed in both launch orders"


def _decoder_control(exe, *, direct_only=False):
    """No encoder, demuxer or device lookup before the direct decoder call."""
    vector = TOOLS.parents[1] / "intelxe-mtl/videotoolbox/tests/h264/apple-vt.264"
    units = [n for n in re.split(b"\x00\x00\x00?\x01", vector.read_bytes()) if n]
    if [u[0] & 31 for u in units[:5]] != [7, 8, 6, 5, 1]:
        raise ValueError("unexpected H.264 control vector")
    packet = plistlib.dumps(dict(sps=units[0], pps=units[1],
                                 frame=len(units[3]).to_bytes(4, "big") + units[3]), fmt=plistlib.FMT_BINARY)
    results = {}
    orders = [("direct", [])]
    if not direct_only:
        orders.append(("metal-first", ["--metal-first"]))
    for order, flags in orders:
        p = subprocess.run([exe, *flags, "--decode-only"], input=packet, capture_output=True, timeout=20)
        raw = json.loads(p.stdout)
        if not isinstance(raw, dict) or raw.get("bootstrap") != order or p.returncode:
            raise ValueError("invalid decoder-only probe result")
        results[order] = raw
    return results


def _measure_vt(exe, metal_first):
    try:
        rc, sample = _run_vt(exe, metal_first=metal_first)
        return dict(sample, rc=rc)
    except (FileNotFoundError, subprocess.TimeoutExpired) as exc:
        return dict(status="unverified", reason=str(exc))
    except (OSError, ValueError) as exc:
        return dict(status="failed", reason=str(exc))


def video_direct():
    """Run a hardware round trip and a decoder-only control in separate cold processes."""
    with tempfile.TemporaryDirectory() as tmp:
        exe = build("video", tmp)
        sample = _measure_vt(exe, False)
        decoder = collect(lambda: _decoder_control(exe, direct_only=True)["direct"])
    mode, reason = _video_path(sample, "direct")
    if decoder.get("osstatus") or decoder.get("status") == "failed":
        decode_mode = "failed"
    elif decoder.get("evidence_mode") == "unverified" or decoder.get("status") == "unverified":
        decode_mode = "unverified"
    elif (decoder.get("status") == "observed" and decoder.get("hardware_decode") is True
          and type(decoder.get("frames")) is int and decoder["frames"] == 1
          and decoder.get("metal_device") is None and decoder.get("metal_init_ms") == 0):
        decode_mode = "observed_auto"
    else:
        decode_mode = "failed"
    priority = ("failed", "unverified", "observed_auto")
    return _collector("video_direct", "vt_roundtrip", min(mode, decode_mode, key=priority.index),
                      roundtrip=sample, roundtrip_reason=reason, decoder_only=decoder,
                      decoder_mode=decode_mode, signoff=False)


def video(quick=False):
    with tempfile.TemporaryDirectory() as tmp:
        exe = build("video", tmp)

        # Keep the previous top-level Metal metrics for consumers. Run direct first
        # so the probe cannot prime any shared service before ordinary application use.
        direct = None if quick else _measure_vt(exe, False)
        row = _collector("video", "vt_roundtrip --metal-first", "unverified", **_measure_vt(exe, True))
        if direct is not None:
            row["direct"] = direct
            if direct.get("osstatus") == -12908:
                row["decoder_only"] = collect(lambda: _decoder_control(exe))
        mode, reason = video_evidence(row)
        row.update(evidence_mode=mode, cts_v_required=[])
        if mode != "observed_auto":
            row.update(reason=reason, cts_v_required=["direct and Metal-first hardware VideoToolbox"])
        return row


def _export_once(exe, tmp, codec, tag, method):
    try:
        p = subprocess.run([exe, codec, method, tmp], capture_output=True, text=True, timeout=12)
    except subprocess.TimeoutExpired as exc:
        stderr = exc.stderr or b""
        if isinstance(stderr, bytes):
            stderr = stderr.decode(errors="replace")
        steps = [s for s in stderr.splitlines() if s in ("append", "finish", "readback")]
        return dict(status="failed", reason="timeout", seconds=exc.timeout,
                    stage=steps[-1] if steps else "startup")
    try:
        row = json.loads(p.stdout)
    except ValueError:
        return dict(status="failed", reason="invalid export output", exit=p.returncode)
    if not isinstance(row, dict):
        return dict(status="failed", reason="invalid export result")
    if row.get("status") == "unverified" and p.returncode == 2:
        return row
    if (p.returncode or row.get("status") != "observed" or row.get("codec") != tag
            or row.get("method") != method
            or row.get("source") != "AVAssetWriter/AVAssetReader" or row.get("synthetic")
            or row.get("hardware_encoder_required") is not True or row.get("resolution") != [1280, 720]
            or row.get("frames") != 90 or row.get("fps") != 30 or row.get("matched_luma_samples") != 720):
        return dict(status="failed", reason="export or readback failed", result=row)
    return row


def export_movies(quick=False):
    """Run both AVFoundation delivery APIs in fresh processes. Never retry away a hang."""
    samples = {method: {"h264": [], "hevc": []} for method in ("ready", "async")}
    failures, gaps = [], []
    with tempfile.TemporaryDirectory() as tmp:
        exe = build("export", tmp)
        for i in range(1 if quick else 3):
            for method in (reversed(samples) if i % 2 else samples):
                for codec, tag in (("h264", "avc1"), ("hevc", "hvc1")):
                    row = _export_once(exe, tmp, codec, tag, method)
                    samples[method][codec].append(row)
                    if row["status"] != "observed":
                        bucket = gaps if row["status"] == "unverified" else failures
                        bucket.append(f"{method}/{codec}/{i+1}")
    mode = "failed" if failures else "unverified" if gaps else "observed_auto"
    return _collector("export", "AVAssetWriter/AVAssetReader", mode, samples=samples,
                      quick=quick, failed=failures, unverified=gaps)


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
    return _collector("storage", "uncached tmpfile F_NOCACHE", "observed_auto",
                      size_mib=size, samples=count,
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
            return dict(enumeration(rows), collector="system_cts_probe.nvme",
                        source="ioreg IONVMeBlockStorageDevice + diskutil")
    keys = ("device_model", "device_revision", "smart_status", "spnvme_linkspeed",
            "spnvme_linkwidth", "spnvme_trim_support")
    return dict(enumeration([{k: d[k] for k in keys if k in d}
                             for bus in profile("NVMe") for d in bus.get("_items", [])]),
                collector="system_cts_probe.nvme", source="system_profiler SPNVMeDataType")


def _corewlan_snapshot():
    raw = command("osascript", "-l", "JavaScript", "-e", _COREWLAN_JS)
    if not raw:
        return None
    data = json.loads(raw)
    return data if isinstance(data, dict) else None


def _wifi_from_corewlan(cw):
    if not cw or not cw.get("present"):
        return None
    rssi_val = cw.get("rssi")
    connected = isinstance(rssi_val, (int, float)) and -127 <= rssi_val < 0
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
    return dict(
        enumeration([dict(status=status, phy=phy, rate_mbps=rate, channel=channel)]),
        collector="system_cts_probe.wifi",
        source="CoreWLAN",
        interface=cw.get("name"),
        power_on=bool(cw.get("power")),
        connected=connected,
        rssi_dbm=int(rssi_val) if connected else None,
        rate_mbps=rate,
        phy=phy,
        channel=channel,
        cts_v_required=["wireless throughput", "roaming"],
    )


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
    return dict(enumeration(rows), collector="system_cts_probe.wifi",
                source="system_profiler SPAirPortDataType",
                cts_v_required=["wireless throughput", "roaming"])


def rssi(cw=None):
    if cw is not None:
        raw_val = cw.get("rssi") if cw.get("present") else None
        if raw_val is None:
            return _collector("rssi", "CoreWLAN", "unverified", reason="no valid default Wi-Fi RSSI")
        value = int(raw_val)
    else:
        value = int(command("osascript", "-l", "JavaScript", "-e",
                            'ObjC.import("CoreWLAN"); $.CWWiFiClient.sharedWiFiClient.interface.rssiValue'))
    if not -127 <= value < 0:
        return _collector("rssi", "CoreWLAN", "unverified", reason="no valid default Wi-Fi RSSI")
    return _collector("rssi", "CoreWLAN", "observed_auto", dbm=value)


def usb_c():
    ports = command("ioreg", "-r", "-c", "AppleUSBHostPort", "-d1", "-l", "-w0")
    names = []
    details = []
    for part in ports.split("+-o ")[1:]:
        conn = re.search(r'"UsbConnector" = (8|9|10)\b', part)
        if not conn:
            continue
        name = part.split()[0]
        cls = re.search(r"<class ([^,]+),", part)
        names.append(name)
        details.append(dict(name=name, connector_type=int(conn[1]),
                            port_class=cls[1] if cls else None))
    return dict(enumeration(names), collector="system_cts_probe.usb_c",
                source="ioreg AppleUSBHostPort",
                port_count=len(details), ports=details,
                cts_v_required=["USB-C hotplug & power/data transfer"])


def hid(tree=None):
    if tree is None:
        tree = command("ioreg", "-p", "IOService", "-w0")
    classes = set(re.findall(r"<class ([^,]+),", tree))
    return {
        name: dict(enumeration(sorted(c for c in classes if name in c.lower())),
                   collector=f"system_cts_probe.{name}", source="ioreg IOService")
        for name in ("keyboard", "trackpad")
    }


def _parse_ioreg_bool(text, key):
    m = re.search(rf'"{re.escape(key)}"\s*=\s*(Yes|No|true|false)', text)
    if not m:
        return None
    return m[1].lower() in ("yes", "true")


def _parse_ioreg_int(text, key):
    m = re.search(rf'"{re.escape(key)}"\s*=\s*(-?\d+)\b', text)
    return int(m[1]) if m else None


def _parse_ioreg_str(text, key):
    m = re.search(rf'"{re.escape(key)}"\s*=\s*"([^"]*)"', text)
    return m[1] if m else None


def gestures(tree=None, mt_raw=None):
    raw = mt_raw if mt_raw is not None else command("ioreg", "-r", "-c", "AppleMultitouchTrackpadHIDEventDriver", "-d", "1", "-w0")
    drivers = sorted(set(re.findall(r"<class ([^,]*Trackpad[^,]*),", raw)))
    if not drivers and tree:
        drivers = sorted(set(re.findall(r"<class ([^,]*MultitouchTrackpad[^,]*),", tree)))
    mt_hid = _parse_ioreg_bool(raw, "MTHIDDevice")
    built_in = _parse_ioreg_bool(raw, "MT Built-In")
    report_rate = _parse_ioreg_int(raw, "HIDPointerReportRate")
    four_finger = _parse_ioreg_bool(raw, "TrackpadFourFingerGestures")
    three_finger = _parse_ioreg_bool(raw, "TrackpadThreeFingerDrag")
    momentum = _parse_ioreg_bool(raw, "TrackpadMomentumScroll")
    force = _parse_ioreg_bool(raw, "ForceSupported")
    return dict(
        enumeration(drivers),
        collector="system_cts_probe.gestures",
        source="ioreg AppleMultitouchTrackpadHIDEventDriver",
        mt_hid_device=mt_hid,
        built_in=built_in,
        report_rate_hz=report_rate,
        four_finger_gestures=four_finger,
        three_finger_drag=three_finger,
        momentum_scroll=momentum,
        force_supported=force,
        cts_v_required=["live multitouch gesture input"],
    )


def _bluetooth(cw=None):
    if isinstance(cw, dict) and cw.get("bt_present") and cw.get("bt_power") in (0, 1):
        return dict(enumeration(["attrib_on" if cw["bt_power"] == 1 else "attrib_off"]),
                    collector="system_cts_probe.bluetooth", source="IOBluetooth")
    return dict(enumeration([
        b["controller_properties"]["controller_state"] for b in profile("Bluetooth")
        if b.get("controller_properties", {}).get("controller_state")
    ]), collector="system_cts_probe.bluetooth", source="system_profiler SPBluetoothDataType")


def _parse_uvc_devices(raw):
    devices = []
    blocks = re.split(r"(?=\+-o [^\n]+<class IOUSBHostDevice,)", raw)
    for block in blocks:
        if "<class IOUSBHostDevice," not in block:
            continue
        if not (re.search(r'"bInterfaceClass"\s*=\s*14\b', block)
                or re.search(r"Camera|UVC", block, re.I)):
            continue
        name = _parse_ioreg_str(block, "USB Product Name")
        if not name:
            hdr = re.search(r"\+-o ([^@\n<]+)", block)
            name = hdr[1].strip() if hdr else None
        if not name:
            continue
        vid = _parse_ioreg_int(block, "idVendor")
        pid = _parse_ioreg_int(block, "idProduct")
        uvc_ctrl = bool(re.search(r'"bInterfaceClass"\s*=\s*14\b.*?"bInterfaceSubClass"\s*=\s*1\b', block, re.S))
        uvc_stream = bool(re.search(r'"bInterfaceClass"\s*=\s*14\b.*?"bInterfaceSubClass"\s*=\s*2\b', block, re.S))
        uvc_assistant = "UVCAssistant" in block
        devices.append(dict(name=name, vendor_id=vid, product_id=pid,
                            uvc_control=uvc_ctrl, uvc_streaming=uvc_stream,
                            uvc_assistant=uvc_assistant))
    return devices


def camera(tree=None, uvc_raw=None):
    devices = []
    if uvc_raw is not None:
        devices = _parse_uvc_devices(uvc_raw)
    elif tree is None:
        try:
            devices = _parse_uvc_devices(command("ioreg", "-r", "-c", "IOUSBHostDevice", "-l", "-w0"))
        except Exception:
            devices = []
    names = sorted({d["name"] for d in devices})
    if not names and tree:
        names = sorted(set(re.findall(r"\+-o ([^@\n]*Camera[^@\n]*)@", tree, re.I)))
    if not names:
        names = [c["_name"] for c in profile("Camera") if c.get("_name")]
    return dict(
        enumeration(names),
        collector="system_cts_probe.camera",
        source="ioreg IOUSBHostDevice UVC + SPCameraDataType",
        devices=devices,
        cts_v_required=["camera frame capture"],
    )


_camera = camera


def _thunderbolt(tree=None):
    if tree:
        if "IOThunderboltController" not in tree and "Thunderbolt" not in tree:
            return dict(enumeration([]), collector="system_cts_probe.thunderbolt",
                        source="ioreg IOService")
    return dict(enumeration([b["_name"] for b in profile("Thunderbolt") if b.get("_name")]),
                collector="system_cts_probe.thunderbolt", source="system_profiler SPThunderboltDataType")


def wake_evidence(row):
    """Validate a completed board S0ix cycle independently of collector labels."""
    lpit = row.get("lpit_status")
    last = row.get("last_sleep")
    if isinstance(lpit, str) and lpit.strip().lower() in ("failed", "failure", "error", "fail"):
        return "failed", "LPIT failure"
    if isinstance(last, str) and re.search(r"\b(failed|failure|error)\b", last, re.I):
        return "failed", "S0ix recovery failed"
    system_counts = (row.get("sleep_count"), row.get("user_wake_count"))
    if row.get("evidence_mode") == "observed_auto" and (
            row.get("sleep_disabled") is True or any(
                n is not None and (type(n) is not int or n < 1) for n in system_counts)):
        return "failed", "observed wake contradicts system sleep/wake counters or policy"
    if row.get("sleep_disabled") is not False or any(type(n) is not int or n < 1 for n in system_counts):
        return "unverified", "missing sleep-enabled system sleep/wake cycle"
    cycles = row.get("s0ix_sleep_count")
    if row.get("s0ix_driver") is not True or type(cycles) is not int or cycles < 1:
        return "unverified", "missing S0ix driver or completed S0ix cycle"
    if lpit != "ok" or not sn740_verified(row, cycles):
        return "unverified", "missing LPIT or matching S0ix D0 recovery evidence"
    return "observed_auto", "S0ix cycle and D0 recovery verified"


def wake(stats_raw=None, root_raw=None, s0ix_raw=None):
    stats = stats_raw if stats_raw is not None else command("pmset", "-g", "stats")
    counts = {k: int(v) for k, v in re.findall(
        r"^(Sleep Count|Dark Wake Count|User Wake Count):\s*(\d+)", stats, re.M)}
    sleep_count = counts.get("Sleep Count")
    dark_wake_count = counts.get("Dark Wake Count")
    user_wake_count = counts.get("User Wake Count")

    root_text = root_raw if root_raw is not None else command("ioreg", "-r", "-c", "IOPMrootDomain", "-d", "1", "-w0")
    sleep_disabled = _parse_ioreg_bool(root_text, "SleepDisabled")
    wake_type = _parse_ioreg_str(root_text, "Wake Type")
    wake_reason = _parse_ioreg_str(root_text, "Wake Reason")

    s0ix_text = s0ix_raw
    if s0ix_text is None:
        try:
            s0ix_text = command("ioreg", "-r", "-c", "S0ixStandby", "-d", "1", "-w0")
        except Exception:
            s0ix_text = ""
    s0ix_driver = "<class S0ixStandby," in s0ix_text
    lpit_status = _parse_ioreg_str(s0ix_text, "LPIT status") if s0ix_driver else None
    s0ix_cycles = _parse_ioreg_int(s0ix_text, "Sleep count") if s0ix_driver else None
    last_sleep = _parse_ioreg_str(s0ix_text, "PCI-PM L1.2 last sleep") if s0ix_driver else None

    row = dict(
        sleep_count=sleep_count,
        dark_wake_count=dark_wake_count,
        user_wake_count=user_wake_count,
        sleep_disabled=sleep_disabled,
        wake_type=wake_type,
        wake_reason=wake_reason,
        s0ix_driver=s0ix_driver,
        lpit_status=lpit_status,
        s0ix_sleep_count=s0ix_cycles,
        last_sleep=last_sleep,
    )
    mode, reason = wake_evidence(row)
    return _collector("wake", "pmset stats + ioreg IOPMrootDomain/S0ixStandby", mode,
                      reason=reason, **row,
                      cts_v_required=[] if mode == "observed_auto" else ["completed S0ix/wake cycle"])


def power():
    raw, info = fresh_snapshot()
    domains = smc_domains({"flmhpm.smc": raw})
    states = {v["status"] for v in domains.values()}
    mode = "failed" if "failed" in states else "observed_auto" if states == {"valid"} else "unverified"
    return _collector("power", "debug.flmhpm.smc", mode, domains=domains, sampling=info)


def battery():
    text = command("pmset", "-g", "batt")
    match = re.search(r"(\d+%[^;]*;[^;]+)", text)
    return (_collector("battery", "pmset -g batt", "observed_auto", state=match[1]) if match else
            _collector("battery", "pmset -g batt", "unverified", reason="battery state unavailable"))


def system_cts(quick, *, include_compute=True, include_video=True):
    with ThreadPoolExecutor(max_workers=10) as pool:
        fut_tree = pool.submit(lambda: collect(lambda: command("ioreg", "-p", "IOService", "-w0")))
        fut_cw = pool.submit(lambda: collect(_corewlan_snapshot))
        fut_storage = pool.submit(lambda: collect(lambda: storage(quick)))
        fut_nvme = pool.submit(lambda: collect(nvme))
        fut_usbc = pool.submit(lambda: collect(usb_c))
        fut_gestures = pool.submit(lambda: collect(gestures))
        fut_uvc = pool.submit(lambda: collect(lambda: command("ioreg", "-r", "-c", "IOUSBHostDevice", "-l", "-w0")))
        fut_power = pool.submit(lambda: collect(power))
        fut_battery = pool.submit(lambda: collect(battery))
        fut_wake = pool.submit(lambda: collect(wake))
        fut_compute = (
            pool.submit(lambda: collect(lambda: compute(quick)))
            if include_compute
            else None
        )
        fut_video = (
            pool.submit(lambda: collect(lambda: video(quick)))
            if include_video
            else None
        )

        tree_res = fut_tree.result()
        tree = tree_res if isinstance(tree_res, str) else ""
        cw_res = fut_cw.result()
        cw = cw_res if isinstance(cw_res, dict) and "evidence_mode" not in cw_res else None
        cw_err = cw_res if isinstance(cw_res, dict) and "evidence_mode" in cw_res else None
        uvc_res = fut_uvc.result()
        uvc_raw = uvc_res if isinstance(uvc_res, str) else None

        fut_bt = pool.submit(lambda: collect(lambda: _bluetooth(cw)))
        fut_cam = pool.submit(lambda: collect(lambda: camera(tree, uvc_raw=uvc_raw)))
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
        gest_res = fut_gestures.result()
        if isinstance(gest_res, dict) and gest_res.get("evidence_mode") == "unverified" and tree:
            gest_res = collect(lambda: gestures(tree, mt_raw=""))
        devices = dict(
            usb_c=fut_usbc.result(),
            camera=fut_cam.result(),
            thunderbolt=fut_tb.result(),
            gestures=gest_res,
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
        wake_res = fut_wake.result()
        if isinstance(wake_res, dict) and wake_res.get("evidence_mode") == "failed":
            thermal["evidence_mode"] = "failed"
        thermal.update(battery=fut_battery.result(), wake=wake_res,
                       cts_v_required=["idle power", "thermal soak", "overnight S0ix/wake"])
        compute_res = (
            fut_compute.result()
            if fut_compute is not None
            else _collector("compute", "mps_vision_probe", "unverified", reason="skipped in --fast mode")
        )
        video_res = (
            fut_video.result()
            if fut_video is not None
            else _collector("video", "vt_roundtrip --metal-first", "unverified", reason="skipped in --fast mode")
        )
    return dict(compute=compute_res, video=video_res, storage=disk, network=network,
                peripherals=devices, power_thermal=thermal)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--quick", action="store_true")
    parser.add_argument("--fast", action="store_true", help="Skip compute and video workloads for a device snapshot")
    parser.add_argument("--video-direct", action="store_true", help="cold H.264 round trip and independent decode, without Metal startup")
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args()
    if args.video_direct:
        if args.quick or args.fast:
            parser.error("--video-direct cannot be combined with --quick or --fast")
        result = collect(video_direct)
        print(json.dumps(dict(video_direct=result), indent=None if args.json else 2))
        sys.exit({"observed_auto": 0, "failed": 1, "unverified": 2}[result["evidence_mode"]])
    print(json.dumps(dict(system_cts=system_cts(args.quick or args.fast,
                                                include_compute=not args.fast,
                                                include_video=not args.fast)),
                     indent=None if args.json else 2))
