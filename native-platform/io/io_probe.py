# SPDX-License-Identifier: MIT
"""FLMH read-only probe. Keep only selected properties, never serials or network names."""
import json
import os
from pathlib import Path
import plistlib
import re
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from power.power_audit import CLASS, NAME, CHILDREN, driver, walk


def query(errors, program, *args, decode=bytes.decode):
    try:
        data = subprocess.check_output([program, *args], timeout=60,
                                       env=dict(os.environ, PATH="/usr/bin:/usr/sbin:/bin:/sbin"))
        return decode(data)
    except (OSError, subprocess.SubprocessError, ValueError, plistlib.InvalidFileException) as exc:
        errors.append(f"{program} {args[-1]} {type(exc).__name__}")
        return None


def stats(raw, fields):
    pairs = dict(re.findall(r"(\w+)=(-?\d+)\b", raw or ""))
    return {k: int(pairs[k]) if k in pairs else None for k in fields.split()}


def binding(node):
    return {k: v for k, v in driver(node).items() if k != "pm"}


def inventory(roots, report, keyboard=None, panel=None):
    nodes = list(walk([roots] if isinstance(roots, dict) else roots))

    def find(*classes):
        return [n for n, _ in nodes if n.get(CLASS) in classes]

    def services(*classes):
        return list(map(binding, find(*classes)))

    def first(key):
        return (report.get(key) or [{}])[0]

    controllers = find("IONVMeController")
    drives = []
    for group in report.get("SPNVMeDataType", []):
        for disk in group.get("_items", []):
            model = disk.get("device_model") or disk.get("_name")
            matches = [c for c in controllers if model and c.get("Model Number") == model]
            speed = disk.get("spnvme_linkspeed")
            drives.append(dict(model=model, interface=disk.get("bsd_name"), speed=speed,
                               generation={"2.5": 1, "5.0": 2, "8.0": 3, "16.0": 4, "32.0": 5}.get(
                                   speed.split()[0]) if speed and speed.endswith(" GT/s") else None,
                               width=disk.get("spnvme_linkwidth"), smart_status=disk.get("smart_status"),
                               smart_exposed=disk.get("smart_status") is not None,
                               controller=binding(matches[0]) if len(matches) == 1 else None))
    wifi = []
    interfaces = {nic.get("_name"): nic for group in report.get("SPAirPortDataType", [])
                  for nic in group.get("spairport_airport_interfaces", [])}
    for node in find("AirportItlwm", "IO80211Controller", "AppleBCMWLANCore"):
        names = {child[NAME] for child, _ in walk(node.get(CHILDREN, []))
                 if re.fullmatch(r"en\d+", child.get(NAME, ""))}
        for name in sorted(names) or [None]:
            current = interfaces.get(name, {}).get("spairport_current_network_information", {})
            rate = current.get("spairport_network_rate")
            wifi.append(dict(interface=name, driver=binding(node), io_link_bps=node.get("IOLinkSpeed"),
                             tx_mbps=int(rate) if str(rate).isdigit() else None,
                             phy=current.get("spairport_network_phymode")))
    bt = first("SPBluetoothDataType").get("controller_properties", {})
    hci = find("IOBluetoothHCIController")
    camera = [binding(n) for n, path in nodes if any("Camera@" in part for part in path)]
    light = find("AppleLMUController", "AppleALS", "AppleAmbientLightSensor", "ACPIAmbientLightSensor")
    return dict(
        nvme=dict(drives=drives, controllers=services("IONVMeController")),
        wifi=wifi,
        bluetooth=dict(drivers=services("IOBluetoothHCIController", "IntelBluetoothFirmware"),
                       interface=hci[0].get("BSD Name") if hci else None, negotiated_mbps=None,
                       connected=hci[0].get("BluetoothTransportConnected") if hci else None,
                       state=bt.get("controller_state"), chipset=bt.get("controller_chipset"),
                       transport=bt.get("controller_transport")),
        keyboard=[dict(driver=binding(n), product=n.get("Product"), transport=n.get("Transport"))
                  for n in find("ApplePS2Keyboard", "IOHIDKeyboardEventDevice", "AppleHIDKeyboard")],
        keyboard_backlight=dict(drivers=services("FLMHSmcSensors", "FLMHKeyboardHID"),
                                **stats(keyboard, "hw_level hw_percent hid_attached last_error readback_mismatch age_ms")),
        display=dict(drivers=services("IntelXeFramebuffer", "AppleBacklightDisplay"),
                     brightness=[n.get("IODisplayParameters", {}).get("brightness")
                                 for n in find("AppleBacklightDisplay")],
                     **stats(panel, "valid requested maximum readback_raw aux_fail")),
        camera=dict(drivers=camera, models=[n.get("spcamera_model-id")
                                            for n in report.get("SPCameraDataType", [])]),
        ambient_light=dict(drivers=list(map(binding, light)),
                           hid_support=light[0].get("HIDServiceSupport") if light else None,
                           power_state=light[0].get("IOPowerManagement", {}).get("CurrentPowerState") if light else None,
                           lux=light[0].get("Lux") if light else None),
        battery=dict(drivers=services("SMCBatteryManager", "AppleSmartBatteryManager", "AppleSmartBattery"),
                     readings=[{key: n.get(key) for key in ("CurrentCapacity", "MaxCapacity", "CycleCount",
                                                           "ExternalConnected", "IsCharging", "Voltage")}
                               for n in find("AppleSmartBattery")]))


def main():
    errors = []
    roots = query(errors, "/usr/sbin/ioreg", "-alw0", decode=plistlib.loads)
    report = {}
    for types in [("SPNVMeDataType", "SPBluetoothDataType", "SPCameraDataType"), ("SPAirPortDataType",)]:
        report.update(query(errors, "/usr/sbin/system_profiler", "-json", *types, decode=json.loads) or {})
    result = inventory(roots or [], report,
                       query(errors, "/usr/sbin/sysctl", "-n", "debug.flmhpm.kbd"),
                       query(errors, "/usr/sbin/sysctl", "-n", "debug.intelxefb_backlight_stats"))
    print(json.dumps(dict(result, errors=errors), indent=2, ensure_ascii=False))
    return int(not roots)


if __name__ == "__main__":
    sys.exit(main())
