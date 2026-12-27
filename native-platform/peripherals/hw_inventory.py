# SPDX-License-Identifier: MIT
"""Quiet HAL observation and service provenance on macOS."""
import csv
import io
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from power.power_audit import CLASS, devices, driver, encode, registry, run, walk


def audio():
    with tempfile.TemporaryDirectory() as tmp:
        exe = str(Path(tmp) / "hal")
        subprocess.run(["xcrun", "clang", "-std=c11", "-Wall", "-Wextra", "-Werror",
                        str(HERE/"hal.c"), "-framework", "CoreAudio", "-framework",
                        "CoreFoundation", "-o", exe], check=True)
        return list(csv.DictReader(io.StringIO(run(exe)), delimiter="\t"))


def inventory(roots):
    services = []
    for n, path in walk(roots):
        if re.search("PS2|Keyboard|Backlight|FLMH|Sensor|Ambient|BatteryManager|Thunderbolt|"
                     "UCSI|TypeC|AirportItlwm$|NVMeController|HDAController|USBXHCIPCI|"
                     "USBMassStorageDriver$|VoodooInput$|VoodooI2CHIDDevice", n.get(CLASS, ""), re.I):
            services.append(dict(path="/".join(path), **driver(n)))
    sp = json.loads(run("system_profiler", "-json", "SPThunderboltDataType", "SPCameraDataType"))
    return dict(services=services, usb=devices(roots)[1],
                thunderbolt=[d.get("Thunderbolt", d.get("_name")) for d in sp["SPThunderboltDataType"]],
                cameras=[d.get("spcamera_model-id") for d in sp["SPCameraDataType"]],
                hal_window_s=2, audio=audio())


if __name__ == "__main__":
    print(json.dumps(inventory(registry()), default=encode, indent=2, ensure_ascii=False))
