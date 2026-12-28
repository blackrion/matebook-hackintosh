# SPDX-License-Identifier: MIT
"""Read-only audit of the two 25G342 baseline binaries, never link against them."""
from pathlib import Path
import plistlib
import re
import subprocess
import sys
import tempfile


def run(*args):
    return subprocess.check_output(args, text=True)


def audit(bundle, name, uuid, counts, libraries, required, missing):
    binary = bundle / "Contents/MacOS" / name
    info = plistlib.loads((bundle / "Contents/Info.plist").read_bytes())
    if (uuid not in run("dwarfdump", "--uuid", binary)
            or info.get("OSBundleRequired") != required or info["OSBundleLibraries"] != libraries):
        sys.exit(f"{name}: wrong reference build or declaration")
    root = Path("/System/Library/KernelCollections")
    boot = root / "BootKernelExtensions.kc"
    system = root / "SystemKernelExtensions.kc"
    report = run("kmutil", "libraries", "--boot-path", boot, "--bundle-path", bundle.resolve(),
                 "--unsupported")
    imports = set(run("nm", "-ju", binary).split())
    rows = {}
    for symbol, path, owner in re.findall(r"^\s*(\S+) in (\S+): (\S+)", report, re.M):
        expected = system if owner == "com.apple.iokit.IOGraphicsFamily" else boot
        if symbol in rows or Path(path) != expected or symbol not in imports:
            sys.exit(f"{name}: unexpected resolution {symbol} {path} {owner}")
        rows[symbol] = ("BootKC" if expected == boot else "SystemKC", owner)
    early = sum(row[0] == "BootKC" for row in rows.values())
    if (early, len(rows)-early) != counts or imports - rows.keys() != missing:
        sys.exit(f"{name}: changed KC boundary or unreported imports")
    print(f"{name} BootKC={early} SystemKC={len(rows)-early} unreported={len(missing)} total={len(imports)}")
    for symbol in sorted(imports):
        print(*rows.get(symbol, ("unreported", "-")), symbol, sep="\t")


if __name__ == "__main__":
    if len(sys.argv) != 3 or run("sw_vers", "-buildVersion").strip() != "25G342":
        sys.exit("Requires 25G342 and paths to IntelXe.kext and IntelXeFB.kext")
    # Identify actual boot sources separately from the symbol provider KC.
    oc = Path(sys.argv[1]).resolve().parents[1]
    config = plistlib.loads((oc / "config.plist").read_bytes())
    entries = config["Kernel"]["Add"]
    enabled = [e["BundlePath"] for e in entries if e["Enabled"]]
    if "IntelXe.kext" not in enabled or any("IntelXeFB.kext" in path for path in enabled):
        sys.exit("Unexpected OpenCore Kernel/Add baseline")
    # Schema only. Never stage a boot configuration with the review artifacts.
    slot = next(i for i, e in enumerate(entries) if e["Enabled"] and e["BundlePath"] == "IntelXe.kext")
    entries[slot:slot+1] = [
        dict(entries[slot], BundlePath=f"{name}.kext", ExecutablePath=f"Contents/MacOS/{name}",
             Comment=name) for name in ("XeFramebuffer", "XeGraphics")]
    with tempfile.TemporaryDirectory() as tmp:
        probe = Path(tmp) / "config.plist"
        probe.write_bytes(plistlib.dumps(config, sort_keys=False))
        for file in (oc / "config.plist", probe):
            report = run("ocvalidate", file)
            if "OpenCore version 1.0.8!" not in report or "No issues found" not in report:
                sys.exit("Requires OpenCore 1.0.8 schema validation")
    print("ocvalidate 1.0.8: baseline + temporary FB-first pair passed (syntax only)")
    bundle = Path(sys.argv[2]).resolve()
    data = plistlib.loads((bundle / "Contents/Info.plist").read_bytes())
    mtl = data["IOKitPersonalities"]["IntelXeFB-MTL"]
    if (mtl.get("IOPCIMatch") != "0x7d558086" or mtl.get("IOMatchCategory") != "IOFramebuffer"
            or mtl.get("IOPropertyMatch") != {"IntelXeReady": True}):
        sys.exit("Unexpected 7D55 reference personality")
    aux = run("kmutil", "inspect", "-A", "/Library/KernelCollections/AuxiliaryKernelExtensions.kc",
              "--show-kext-uuids")
    loaded = run("kmutil", "showloaded")
    for path in (Path(sys.argv[1]), bundle):
        info = plistlib.loads((path / "Contents/Info.plist").read_bytes())
        binary = path / "Contents/MacOS" / info["CFBundleExecutable"]
        uuid = run("dwarfdump", "--uuid", binary).split()[1]
        identifier = info["CFBundleIdentifier"]
        if not any(identifier + " " in row and uuid in row for row in loaded.splitlines()):
            sys.exit(f"{identifier}: loaded UUID mismatch")
        if path == bundle and not any(identifier in row and str(bundle) in row and uuid in row
                                      for row in aux.splitlines()):
            sys.exit("Missing matching AuxKC framebuffer")
    print("OC Kernel/Add: IntelXe only of the pair; IntelXeFB: AuxKC, both loaded UUIDs match")
    common = {"com.apple.kpi." + k: "10.0.0" for k in ("bsd", "iokit", "libkern", "mach")}
    common["com.apple.iokit.IOPCIFamily"] = "1.1"
    slots = {"__ZN9IOService19_RESERVEDIOService0Ev", "__ZN9IOService19_RESERVEDIOService1Ev"}
    audit(Path(sys.argv[1]), "IntelXe", "AA89A8D9-7C4C-37BE-AD6C-4B6A080EFB5E", (462, 0),
          {**common, "com.apple.kpi.unsupported": "10.0.0"}, "Root", slots)
    audit(Path(sys.argv[2]), "IntelXeFB", "01ABBC6F-BCF4-39A4-A9D5-D73676B754F1", (369, 86),
          {**common, "com.apple.iokit.IOGraphicsFamily": "1.0.0"}, None,
          slots | {"__ZN13IOFramebuffer23_RESERVEDIOFramebuffer1Ev",
                   "__ZN13IOFramebuffer23_RESERVEDIOFramebuffer2Ev", "_kauth_cred_issuser"})
