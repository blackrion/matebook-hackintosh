#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Read the boot DSDT and registry without evaluating any ACPI methods."""
import hashlib
import json
from pathlib import Path
import plistlib
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from acpi.ssdt_audit import ACPI, TOKEN, parse
from acpi.verify_minimal_set import EC, ROLLBACK

LID, PWRB = EC+".LID_", EC+".PWRB"
TABLES = {
    "DEEPIDLE": {"_SB_.LPS0": "Method", "_GPE.LXEN": "Method"},
    "LIDWAKE": {LID+"._PRW": "Method"},
    "LID-PRW0": {LID+".PRW0": "Name"},
    "PWRB-PRW0": {PWRB+".PRW0": "Name"},
}
# ioreg's serialized properties omit this on-demand dictionary.
READ_DSDT = """
import Foundation
import IOKit
let e = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("AppleACPIPlatformExpert"))
guard let t = IORegistryEntryCreateCFProperty(e, "ACPI Tables" as CFString,
    kCFAllocatorDefault, 0)?.takeRetainedValue() as? [String:Data],
    let d = t["DSDT"] else { exit(1) }
FileHandle.standardOutput.write(d)
"""


def disassemble(aml):
    if (len(aml) < 36 or aml[:4] != b"DSDT" or
            int.from_bytes(aml[4:8], "little") != len(aml) or sum(aml) % 256):
        raise ValueError("invalid boot DSDT")
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp)/"DSDT.aml"
        path.write_bytes(aml)
        subprocess.run(["iasl", "-d", path.name], cwd=tmp, check=True, capture_output=True)
        return path.with_suffix(".dsl").read_text()


def nodes(tree, path=""):
    path += "/" + tree["IORegistryEntryName"]
    for name in ("HWEC", "HWEC/LID", "HWEC/PWRB"):
        if path.endswith("/_SB/PC00/LPCB/"+name):
            yield name, {k: v for k, v in tree.items() if k.startswith("acpi-wake-") or k == "_STA"}
    for child in tree.get("IORegistryEntryChildren", []):
        yield from nodes(child, path)


def inspect_table(name, source):
    table = parse(source)
    body = "".join(t for t in TOKEN.findall(source) if not t.startswith("/"))
    packages = re.findall(r"Package\(0x02\)\{(\w+),(\w+)\}", body)
    expected = [] if name == "DEEPIDLE" else [("0x6E", "0x03")]
    if name == "LIDWAKE":
        expected.append(("0x6E", "Zero"))
    guards = [o["argument"] for o in table["osi"]]
    if (table["definitions"] != TABLES[name] or packages != expected or
            guards != ["Darwin"] * {"DEEPIDLE": 2, "LIDWAKE": 1}.get(name, 0)):
        raise ValueError("unexpected wake contract: "+name)
    return dict(definitions=table["definitions"], packages=packages, osi=guards,
                rollback=ROLLBACK[name])


def report(dsdt, plane, driver):
    integers = {}
    definitions = parse(dsdt, integers=integers)["definitions"]
    gpe = integers.get(EC+"._GPE")
    targets = [EC+"."+key for key in ("_GPE", "_Q81", "XLID", "LIDV")]
    targets += [d+"."+k for d in (LID, PWRB) for k in ("_LID", "_PRW", "_PSW", "_S0W", "PRW0")]
    targets += list(TABLES["DEEPIDLE"])
    tables = {name: inspect_table(name, (ACPI/"sleep-lab"/f"SSDT-{name}.dsl").read_text())
              for name in TABLES}
    props = ("Lid device", "Power button device", "EC filter", "EC GPE now", "EC wake",
             "Sleep count", "Total residency us", "CFBundleIdentifier")
    devices = dict(nodes(plane))
    errors = [key+" missing" for key in ("HWEC", "HWEC/LID", "HWEC/PWRB") if key not in devices]
    errors += ["DSDT collision "+key for table in TABLES.values() for key in table if key in definitions]
    for k in ("acpi-wake-gpe", "acpi-wake-s0-gpe"):
        if devices.get("HWEC/LID", {}).get(k) != 0x6e:
            errors.append("LID "+k+" absent or changed")
    if gpe != 0x6e:
        errors.append("HWEC._GPE absent or changed")
    for key in (LID+"._LID", EC+"._Q81", EC+".XLID"):
        if definitions.get(key) != "Method":
            errors.append("missing boot method "+key)
    if devices.get("HWEC/PWRB", {}).get("acpi-wake-type") != 1:
        errors.append("PWRB wake type absent or changed")
    if not driver:
        errors.append("S0ixStandby unavailable")
    else:
        for key, expected in (("Lid device", "_PRW GPE 0x6e, PRW0 GPE 0x6e"),
                              ("Power button device", "_PRW none, PRW0 GPE 0x6e")):
            if not driver.get(key, "").endswith(expected):
                errors.append("S0ixStandby changed: "+key)
    return dict(ec_gpe=gpe, boot_dsdt={k: definitions.get(k) for k in targets}, factory_verified=False,
                source=tables, registry=devices, S0ixStandby={k: driver.get(k) for k in props},
                errors=errors, retirement="HOLD: independent sleep and wake baseline required")


def main():
    aml = subprocess.check_output(["swift", "-e", READ_DSDT])
    plane = plistlib.loads(subprocess.check_output(["ioreg", "-alp", "IOACPIPlane"]))
    services = plistlib.loads(subprocess.check_output(["ioreg", "-arc", "S0ixStandby", "-d1"]))
    result = report(disassemble(aml), plane, services[0] if len(services) == 1 else {})
    result["boot_dsdt_sha256"] = hashlib.sha256(aml).hexdigest()
    print(json.dumps(result, ensure_ascii=False, indent=2))
    return int(bool(result["errors"]))


if __name__ == "__main__":
    sys.exit(main())
