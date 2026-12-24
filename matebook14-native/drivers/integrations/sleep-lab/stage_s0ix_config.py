"""Validate a disposable OC mirror and publish only an offline config copy."""
import argparse
from copy import deepcopy
import os
from pathlib import Path
import plistlib
import re
import subprocess
import sys
import tempfile

from build_s0ix import HERE, OUT, NAME, VERSION, prepare, verify

ACPI = HERE.parents[2] / "board/flmh-2024/acpi"
sys.path.insert(0, str(ACPI))
from check_dsdt import EC, namespace

GUID = "7C436110-AB2A-4BBB-A880-FE41995C9F82"
ARGS = ("-s0ixlpssd3 -s0ixecfilter -s0ixtpmidle s0ixltrignore=0x02000000 "
        "-s0ixl12 -s0ixl12noclkpm")
TABLES = ("SSDT-DEEPIDLE.aml", "SSDT-LID-PRW0.aml", "SSDT-LIDWAKE.aml", "SSDT-PWRB-PRW0.aml")
KEXT = dict(Enabled=True, Arch="x86_64", BundlePath=NAME, Comment=f"FLMH S0ixStandby {VERSION} SN740 D0",
            ExecutablePath="Contents/MacOS/S0ixStandby", PlistPath="Contents/Info.plist",
            MinKernel="25.0.0", MaxKernel="")


def nv(config):
    return config["NVRAM"]["Add"][GUID]


def index(entries, key):
    result = {}
    for item in entries:
        name = item[key]
        if name.casefold() in result or type(item["Enabled"]) is not bool:
            raise ValueError(f"duplicate or invalid {name}")
        result[name.casefold()] = item
    return result


DEPENDENCIES = {
    "lilu.kext": "as.vit9696.Lilu", "virtualsmc.kext": "as.vit9696.VirtualSMC",
    "flmhplatform.kext": "com.flmh.FLMHPlatform", "amfipass.kext": "com.dhinakg.AMFIPass",
    NAME.casefold(): "com.labrouss.S0ixStandby",
}


def coverage(item):
    if item["Arch"] not in ("Any", "x86_64"):
        raise ValueError("incompatible architecture")
    for key, limit in (("MinKernel", (25, 0, 0)), ("MaxKernel", (25, 99, 99))):
        value = item[key]
        if value == "":
            continue
        if not re.fullmatch(r"[0-9]+(?:\.[0-9]+){2}", value):
            raise ValueError(key)
        version = tuple(map(int, value.split(".")))
        if (version > limit if key == "MinKernel" else version < limit):
            raise ValueError("incomplete Darwin 25 coverage")


def dependency(item, meta):
    coverage(item)
    name = item["BundlePath"].casefold()
    exe = meta.get("CFBundleExecutable")
    if (not exe or "/" in exe or item["ExecutablePath"] != "Contents/MacOS/" + exe
            or item["PlistPath"] != "Contents/Info.plist"
            or meta["CFBundleIdentifier"] != DEPENDENCIES[name]):
        raise ValueError("dependency metadata mismatch " + name)
    if name == "flmhplatform.kext" and meta["CFBundleVersion"] != "1.0.0":
        raise ValueError("wrong platform version")
    if name == NAME.casefold() and meta["CFBundleVersion"] != VERSION:
        raise ValueError("wrong S0ixStandby version")


def baseline(config):
    kernel = config["Kernel"]
    k = index(kernel["Add"], "BundlePath")
    tables = index(config["ACPI"]["Add"], "Path")
    for name, enabled in (("Lilu", True), ("VirtualSMC", True), ("FLMHPlatform", True),
                          ("AMFIPass", True), ("FLMHHybridPM", False)):
        if k[(name + ".kext").casefold()]["Enabled"] != enabled:
            raise ValueError(name)
    for name in DEPENDENCIES:
        if name in k and k[name]["Enabled"]:
            coverage(k[name])
    ec = [p["Enabled"] for p in kernel["Patch"] if p["Identifier"] == "com.apple.driver.AppleACPIEC"]
    if not ec or any(x is not False for x in ec) or tables["ssdt-pnlf.aml"]["Enabled"]:
        raise ValueError("unsafe EC/PNLF state")
    tokens = nv(config)["boot-args"].split()
    for arg in ("amfi=0x80", "ipc_control_port_options=0"):
        if [t for t in tokens if t.partition("=")[0] == arg.partition("=")[0]] != [arg]:
            raise ValueError(arg)
    sleep = [t for t in tokens if "s0ix" in t.lower()]
    if sleep and (sleep != ARGS.split() or not nv(config)["boot-args"].endswith(" " + ARGS)):
        raise ValueError("conflicting S0ix arguments")
    old = k.get(NAME.casefold())
    if sleep and old != KEXT:
        raise ValueError("partial S0ix configuration")
    if old and old["Enabled"] and (old != KEXT or not sleep):
        raise ValueError("unknown active S0ix variant")
    return tables, old, sleep


def overlay(base):
    result = deepcopy(base)
    tables, old, sleep = baseline(result)
    for name in TABLES:
        if name.casefold() in tables:
            if tables[name.casefold()]["Path"] != name:
                raise ValueError("noncanonical AML name")
            tables[name.casefold()]["Enabled"] = True
        else:
            result["ACPI"]["Add"].append(dict(Path=name, Enabled=True, Comment="S0ix lab"))
    adds = result["Kernel"]["Add"]
    if old:
        adds.remove(old)
    adds.append(KEXT.copy())
    if not sleep:
        nv(result)["boot-args"] += " " + ARGS
    return result


def check_diff(base, candidate):
    # Reverse just the allowed changes. plist encoding distinguishes bool from int.
    original, old, sleep = baseline(base)
    restored = deepcopy(candidate)
    adds = restored["Kernel"]["Add"]
    if plistlib.dumps(adds.pop()) != plistlib.dumps(KEXT):
        raise ValueError("S0ix order or metadata")
    if old:
        adds.insert(base["Kernel"]["Add"].index(old), old)
    entries = restored["ACPI"]["Add"]
    current = index(entries, "Path")
    expected = [x["Path"] for x in base["ACPI"]["Add"]]
    expected.extend(name for name in TABLES if name.casefold() not in original)
    if [x["Path"] for x in entries] != expected:
        raise ValueError("unexpected AML placement or order")
    dsdt = "DSDT-FLMH-SCOPE.aml"
    if dsdt not in expected or any(expected.index(n) < expected.index(dsdt) for n in TABLES):
        raise ValueError("experimental AML before DSDT")
    for name in TABLES:
        item = current[name.casefold()]
        if item["Enabled"] is not True:
            raise ValueError(name)
        if name.casefold() in original:
            item["Enabled"] = original[name.casefold()]["Enabled"]
        elif item == dict(Path=name, Enabled=True, Comment="S0ix lab"):
            entries.remove(item)
        else:
            raise ValueError(name)
    args = nv(restored)["boot-args"]
    if not args.endswith(" " + ARGS):
        raise ValueError("S0ix arguments")
    if not sleep:
        nv(restored)["boot-args"] = args[:-len(ARGS)-1]
    if plistlib.dumps(restored) != plistlib.dumps(base):
        raise ValueError("non-S0ix change")


def resource(root, name):
    path = root / name
    if (not name or Path(name).is_absolute() or ".." in Path(name).parts
            or root.resolve() not in path.resolve().parents or not path.is_file()
            or not path.stat().st_size):
        raise ValueError(f"missing or unsafe resource {path}")
    return path


def check_tables(oc, tmp):
    dsdt = resource(oc / "ACPI", "DSDT-FLMH-SCOPE.aml")
    tables = []
    for name in TABLES:
        source = ACPI / "sleep-lab" / Path(name).with_suffix(".dsl")
        path = tmp / name
        subprocess.run(["iasl", "-we", "-p", path.with_suffix(""), source], check=True,
                       stdout=subprocess.DEVNULL)
        if resource(oc / "ACPI", name).read_bytes() != path.read_bytes():
            raise ValueError("stale " + name)
        tables.append(path)
    log = subprocess.check_output(["acpiexec", "-dt", "-l", "-b", "namespace", dsdt, *tables],
                                  stderr=subprocess.STDOUT, text=True, timeout=30)
    nodes = namespace(log)
    for path, kind in (("_SB_.LPS0", "Method"), ("_GPE.LXEN", "Method"),
                       (EC + ".LID_._PRW", "Method"), (EC + ".LID_.PRW0", "Package"),
                       (EC + ".PWRB.PRW0", "Package")):
        if nodes[path][0] != kind or nodes[path][1] == 1:
            raise ValueError("unexpected owner or type " + path)
    if (nodes["_SB_.PEPD"][:2] != ("Device", 1)
            or nodes[EC + "._GPE"][:2] != ("Integer", 1)
            or int(nodes[EC + "._GPE"][2].split()[-1], 16) != 0x6E):
        raise ValueError("unexpected OEM PEPD/GPE")
    for path in tables:
        path.replace(OUT / "aml" / path.name)


def resources(config, oc):
    if not any(t["Path"] == "DSDT-FLMH-SCOPE.aml" and t["Enabled"] for t in config["ACPI"]["Add"]):
        raise ValueError("expected active FLMH DSDT")
    for item in config["ACPI"]["Add"]:
        if item["Enabled"]:
            name = item["Path"]
            resource(oc / "ACPI", name)
    for item in config["Kernel"]["Add"]:
        if not item["Enabled"]:
            continue
        name = item["BundlePath"]
        info = resource(oc / "Kexts", name + "/" + item["PlistPath"])
        meta = plistlib.loads(info.read_bytes())
        if item["ExecutablePath"]:
            resource(oc / "Kexts", name + "/" + item["ExecutablePath"])
        if name.casefold() in DEPENDENCIES:
            dependency(item, meta)
    if verify(oc / "Kexts" / NAME) != verify(OUT / NAME):
        raise ValueError("stale S0ix binary")


def stage(source, oc):
    prepare()
    target = OUT / "s0ix-config.plist"
    if source.resolve() == target.resolve():
        raise ValueError("input must remain immutable")
    base = plistlib.loads(source.read_bytes())
    with tempfile.TemporaryDirectory(dir=OUT) as tmp:
        path = Path(tmp) / "config.plist"
        path.write_bytes(plistlib.dumps(overlay(base)))
        candidate = plistlib.loads(path.read_bytes())
        check_diff(base, candidate)
        resources(candidate, oc)
        if (OUT / "aml").is_symlink():
            raise ValueError("unsafe aml directory")
        (OUT / "aml").mkdir(exist_ok=True)
        check_tables(oc, Path(tmp))
        subprocess.run(["plutil", "-lint", path], check=True)
        log = subprocess.check_output(["ocvalidate", path], stderr=subprocess.STDOUT, text=True)
        print(log)
        if "OpenCore version 1.0.8!" not in log or "No issues found" not in log:
            raise ValueError("expected ocvalidate 1.0.8 success")
        os.replace(path, target)
    print(target)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("baseline", type=Path)
    parser.add_argument("--oc", type=Path, default=OUT / "OC")
    args = parser.parse_args()
    try:
        stage(args.baseline, args.oc)
    except (ValueError, KeyError, TypeError, IndexError, OSError, subprocess.SubprocessError) as exc:
        parser.error(str(exc))
