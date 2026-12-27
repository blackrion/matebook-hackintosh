"""Read-only FLMH snapshot. Only the local report is persisted."""
import datetime
import json
import os
from pathlib import Path
import plistlib
import re
import subprocess
import tempfile
import time

ROOT = Path(__file__).resolve().parents[4]
OUT = Path("/tmp/platform-audit-out")
KDK = Path("/Library/Developer/KDKs/KDK_26.7.3_25G342.kdk")
PC = ("pc2", "pc3", "pc6", "pc7", "pc8", "pc9", "pc10")
GROUPS = {
    "pci": "IOPCIDevice", "usb": "USBHostDevice|USBHostPort|XHC|USB.*Hub|USB.*Port",
    "storage": "NVMe|IONVMe", "wifi": "itlwm|80211|AirPort",
    "audio": "HDA|AudioEngine|AudioDevice", "tb": "Thunderbolt|USB4",
    "cpu": r"^CP[0-9A-F]{2} |AppleACPICPU|X86Platform|FLMHPlatform",
    "display": "IntelXeFrame|IODisplay|AppleBacklightDisplay",
    "input": "TPDX|VoodooGPIO|VoodooI2CServices",
}
PROPS = re.compile(
    r"IOName$|compatible$|acpi-path|pcidebug|vendor-id|device-id|class-code|"
    r"IOPowerManagement|PowerState|PowerManagementCapabilities|Capability Offsets|"
    r"LinkCapabilities|LinkStatus|LinkControl|ASPM|L1SS|L1Sub|D3|PMCSR|suspend|"
    r"USB Product Name|locationID|CFBundleIdentifier$|driver-child-bundle|"
    r"IOInterruptControllers|IOInterruptSpecifiers|gpio|Interrupt Mode|i2cAddress|"
    r"sclHz|addrWidth|_STA|CPPC|_CPC|HWP|cpu-number|apic-id|IntelXeFB|"
    r"IOFBCurrent|IOFBOnline|IOFBDependent|IOPersonalityPublisher|VendorID$|ProductID$|"
    r"^Product$|^Transport$|ReportInterval|TrackpadEmbedded|PrimaryUsage|"
    r"HIDDescriptor|ReportDescriptor|MTEventSource|HIDPointerResolution|DeviceUsagePairs|SupportedHIDEventMask", re.I)


def run(*args):
    return subprocess.check_output(args, cwd=ROOT, timeout=90)


def sysctls(names):
    result = subprocess.run(["sysctl", *names], capture_output=True, text=True, timeout=10)
    values = dict.fromkeys(names)
    key = None
    for line in result.stdout.splitlines():
        if key in values and ": " not in line:
            values[key] += "\n" + line
            continue
        key, _, value = line.partition(": ")
        if key in values:
            values[key] = value
    return values


def fields(value):
    return dict(re.findall(r"(\w+)=([^\s]+)", value or ""))


def sample():
    start = time.monotonic()
    data = sysctls(["debug.intelxefb_frame_trace_summary", "debug.intelxefb_phase_stats",
                    "debug.flmhpm.cstate_info", "debug.intelxe.idle_diag"])
    end = time.monotonic()
    phase = data["debug.intelxefb_phase_stats"] or ""
    irq = re.search(r"vbl\.irq_to_thread .*?\bn=(\d+)", phase)
    return {"t": (start + end) / 2,
            "vbl": int(irq[1]) if irq else None,
            "trace": fields(data["debug.intelxefb_frame_trace_summary"]),
            "pc": fields(data["debug.flmhpm.cstate_info"]),
            "gt": fields(data["debug.intelxe.idle_diag"])}


def delta(a, b):
    return int(b) - int(a) if None not in (a, b) and int(b) >= int(a) else None


def rates(a, b):
    same = all(a["trace"].get(k) is not None and a["trace"][k] == b["trace"].get(k)
               for k in ("epoch", "pipe"))
    span = b["t"] - a["t"]

    def hz(n, seconds):
        return round(n / seconds, 2) if same and n is not None and seconds > 0 else None

    return {"seconds": span,
            "vblank_irq_hz": hz(delta(a["vbl"], b["vbl"]), span),
            **{k + "_hz": hz(delta(a["trace"].get(k), b["trace"].get(k)), span)
               for k in ("flip_n", "last_hw_frame")},
            "pc_delta": {k: delta(a["pc"].get(k), b["pc"].get(k)) for k in PC}}


def registry(root):
    groups = {k: [] for k in GROUPS}

    def visit(node, parent, touch):
        name = node["IORegistryEntryName"]
        cls = node.get("IOObjectClass", "")
        loc = node.get("IORegistryEntryLocation")
        path = parent + "/" + name + ("@" + loc if loc else "")
        touch = touch or name == "I2C0"
        children = node.get("IORegistryEntryChildren", [])
        for group, pattern in GROUPS.items():
            if (group == "input" and touch) or re.search(pattern, name + " " + cls, re.I):
                props = {k: v for k, v in node.items() if PROPS.search(k)}
                if group == "pci":
                    # IOKit power ordinals and default policy cannot establish live link state.
                    props.setdefault("ASPMEnabled", None)
                    props.setdefault("L1SSEnabled", None)
                    props.setdefault("D3State", None)
                if group == "usb":
                    props.setdefault("Suspended", None)
                groups[group].append({"path": path, "class": cls, "id": node["IORegistryEntryID"],
                                      "children": [c.get("IOObjectClass") for c in children],
                                      "properties": props})
        for child in children:
            visit(child, path, touch)

    visit(root, "", False)
    return groups


def lpss():
    result = {}
    for source, base in (("system", Path("/")), ("kdk", KDK)):
        result[source] = {}
        for driver in ("AppleIntelLpssI2C", "AppleIntelLpssI2CController"):
            path = base / "System/Library/Extensions" / (driver + ".kext/Contents/Info.plist")
            result[source][driver] = plistlib.loads(path.read_bytes())["IOKitPersonalities"]
        plugin = "System/Library/Extensions/AppleTopCase.kext/Contents/PlugIns"
        info = base / plugin / "AppleTopCaseDriverV2.kext/Contents/Info.plist"
        personalities = plistlib.loads(info.read_bytes())["IOKitPersonalities"]
        result[source]["trackpad"] = {
            name: {k: spec.get(k) for k in ("IOProviderClass", "IOClass", "VendorID",
                                           "ProductIDArray", "DeviceUsagePairs")}
            for name, spec in personalities.items()
            if spec.get("IOClass") == "AppleMultitouchTrackpadHIDEventDriver"
            and 641 in spec.get("ProductIDArray", [])
        }
    return result


def collect():
    stamp = datetime.datetime.now().astimezone().isoformat()
    raw = json.loads(run("./hacktion", "counters", "--json"))
    first = sample()
    time.sleep(2)
    last = sample()
    nodes = registry(plistlib.loads(run("ioreg", "-alw0")))
    assertions = run("pmset", "-g", "assertions").decode(errors="replace").splitlines()
    patterns = {"audio": "audio|hda", "wifi": "wifi|wi-fi|airport|itlwm",
                "storage": "nvme", "usb": "usb|xhc"}
    log = run("pmset", "-g", "log").decode(errors="replace")
    wakes = [s.strip() for s in log.splitlines()
             if re.search(r"\b(?:Dark)?Wake from|Wake reason", s, re.I)][-8:]
    keys = ["kern.sched", "hw.logicalcpu", "hw.physicalcpu", "hw.nperflevels",
            "machdep.xcpm.mode", "debug.hc_stat", "debug.hc_boost",
            "debug.flmhpm.on", "debug.flmhpm.hwp_caps", "debug.flmhpm.last_pm_enable",
            "debug.flmhpm.idle_diag", "debug.flmhpm.cstate_info", "debug.flmhpm.route"]
    keys += [f"hw.perflevel{i}.{k}" for i in range(2) for k in ("name", "physicalcpu", "logicalcpu")]
    display = sysctls(["debug.intelxefb_" + k for k in
                       ("psr_stats", "dmc_stats", "panel_snapshot", "tile4_stats")])
    return {"schema": 1, "started": stamp, "build": run("sw_vers", "-buildVersion").decode().strip(),
            "counters": {k: raw[k] for k in ("power_cstate", "color_panel", "display_120hz",
                                              "sched_io", "gpu_sync")},
            "samples": [first, last], "rates": rates(first, last),
            "display": {k: fields(v) for k, v in display.items()},
            "cpu": sysctls(keys), "registry": nodes, "lpss": lpss(),
            "pm": {"settings": run("pmset", "-g").decode(), "assertions": assertions,
                   "by_device": {k: [s for s in assertions if re.search(p, s, re.I)]
                                 for k, p in patterns.items()}, "recent_wakes": wakes},
            "kexts": [s.split()[5:7] for s in run("kextstat", "-l").decode().splitlines()
                      if len(s.split()) >= 7 and s.split()[0].isdigit()]}


def validate(report):
    def require(obj, keys):
        missing = [k for k in keys if obj.get(k) is None]
        if missing:
            raise ValueError("missing: " + ", ".join(missing))

    require(report, "started build samples registry lpss kexts cpu pm counters display rates".split())
    if report.get("schema") != 1 or len(report["samples"]) != 2 or not report["kexts"]:
        raise ValueError("invalid report")
    require(report["registry"], GROUPS)
    for group in ("input", "pci", "usb", "cpu", "display"):
        if not report["registry"][group]:
            raise ValueError("empty registry group " + group)
        for node in report["registry"][group]:
            require(node, ("id", "class", "path", "children", "properties"))
    for row in report["samples"]:
        require(row["pc"], PC)
        require(row["gt"], ("rc6_valid", "rc6_raw"))
        require(row["trace"], ("epoch", "pipe", "flip_n", "last_hw_frame"))
        require(row, ("vbl", "t"))
    require(report["pm"], ("settings", "assertions", "by_device", "recent_wakes"))
    require(report["cpu"], ("kern.sched", "hw.logicalcpu", "hw.nperflevels"))
    require(report["lpss"], ("system", "kdk"))
    for source in report["lpss"].values():
        require(source, ("AppleIntelLpssI2C", "AppleIntelLpssI2CController", "trackpad"))
    c = report["counters"]
    require(c["display_120hz"], ("effective_depth", "two_surfaces", "vbl_miss"))
    require(c["power_cstate"], PC + ("p_pkg_mw", "p_ia_mw", "p_gt_mw"))
    require(c["sched_io"], "bg_e bg_p fg_e fg_p hc_boost sleep_disabled".split())
    require(c["color_panel"], "psr_enabled psr2_ready fbc dmc_ver".split())
    require(report["display"]["debug.intelxefb_psr_stats"], ("reason", "psr2_reason"))
    require(report["display"]["debug.intelxefb_dmc_stats"], ("dc_reason",))
    if report["rates"] != rates(*report["samples"]):
        raise ValueError("inconsistent rates")


def main():
    os.umask(0o077)
    report = collect()
    payload = json.dumps(report, indent=2, ensure_ascii=False,
                         default=lambda v: "hex:" + v.hex())
    validate(json.loads(payload))
    OUT.mkdir(mode=0o700, exist_ok=True)
    with tempfile.NamedTemporaryFile("w", dir=OUT, delete=False) as f:
        f.write(payload + "\n")
    dest = OUT / "audit.json"
    os.replace(f.name, dest)
    c = report["counters"]
    p, s = c["power_cstate"], c["sched_io"]
    print(dest, report["started"])
    print("Package/IA/GT mW", *(p[k] for k in ("p_pkg_mw", "p_ia_mw", "p_gt_mw")),
          "sleep_dis", s["sleep_disabled"])
    print({k: p[k] for k in PC}, report["rates"])
    print(c["color_panel"], report["display"]["debug.intelxefb_psr_stats"]["reason"])
    print("bg E/P, fg P/E, boost", *(s[k] for k in ("bg_e", "bg_p", "fg_p", "fg_e", "hc_boost")))
    print("DC", report["display"]["debug.intelxefb_dmc_stats"]["dc_reason"],
          "last wake", report["pm"]["recent_wakes"][-1:] or "unknown")
    print("Registry", {k: len(v) for k, v in report["registry"].items()})
    for row in report["registry"]["input"]:
        if row["class"] in ("VoodooI2CDeviceNub", "AppleMultitouchTrackpadHIDEventDriver"):
            print(row["path"], row["properties"].get("Interrupt Mode", ""))


if __name__ == "__main__":
    main()
