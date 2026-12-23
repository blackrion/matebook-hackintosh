import argparse, json, plistlib, subprocess, tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
GUID = "7C436110-AB2A-4BBB-A880-FE41995C9F82"


def compose(profile):
    config = plistlib.loads((HERE / "config.template.plist").read_bytes())
    spec = json.loads((HERE / "profiles" / (profile + ".json")).read_text())
    nv = config["NVRAM"]["Add"][GUID]
    args = nv["boot-args"].split()
    if "remove" in spec:
        args.remove(spec["remove"])
    if "add" in spec:
        args.append(spec["add"])
    if spec.get("disable_ec_patch"):
        patches = [p for p in config["Kernel"]["Patch"]
                   if p["Identifier"] == "com.apple.driver.AppleACPIEC"]
        if len(patches) != 1 or not patches[0]["Enabled"] or any(
            patches[0][key] != "25.6.0" for key in ("MinKernel", "MaxKernel")
        ):
            raise ValueError("expected one enabled Darwin 25.6.0 AppleACPIEC patch")
        patches[0]["Enabled"] = False
    if "sleep" in spec:
        if profile != "lab-s0ix" or any("s0ix" in arg.lower() for arg in args):
            raise ValueError("S0ix requires an isolated profile and clean boot arguments")
        sleep = spec["sleep"]
        args.extend(sleep["boot_args"])
        for name in sleep["tables"]:
            table = HERE.parent / "acpi/sleep-lab" / (name + ".dsl")
            if not table.is_file() or table.stem != name:
                raise ValueError(f"invalid sleep table {name}")
            config["ACPI"]["Add"].append(
                dict(Enabled=True, Path=name + ".aml", Comment="S0ix lab")
            )
        config["Kernel"]["Add"].append(
            dict(
                Arch="x86_64",
                BundlePath="S0ixStandby.kext",
                Comment="Isolated USB only - FLMH SN740 D0",
                Enabled=True,
                ExecutablePath="Contents/MacOS/S0ixStandby",
                MaxKernel="",
                MinKernel="25.0.0",
                PlistPath="Contents/Info.plist",
            )
        )
    nv["boot-args"] = " ".join(args)
    if spec.get("audit"):
        config["Kernel"]["Add"].insert(
            1,
            dict(
                Arch="x86_64",
                BundlePath="NMTrust.kext",
                Comment="Offline review only",
                Enabled=False,
                ExecutablePath="Contents/MacOS/NMTrust",
                MaxKernel="",
                MinKernel="25.0.0",
                PlistPath="Contents/Info.plist",
            ),
        )
    return config


if __name__ == "__main__":
    a = argparse.ArgumentParser()
    a.add_argument(
        "profile", choices=[x.stem for x in (HERE / "profiles").glob("*.json")]
    )
    name = a.parse_args().profile
    out = (
        Path(tempfile.mkdtemp(prefix="matebook14-native-config-", dir="/tmp"))
        / "config.plist"
    )
    out.write_bytes(plistlib.dumps(compose(name)))
    subprocess.run(["ocvalidate", out], check=True)
    print(out)
