"""Inspect a trusted local DSDT with ACPICA load-only namespace diagnostics."""
import argparse
import hashlib
from pathlib import Path
import re
import subprocess

EC = "_SB_.PC00.LPCB.HWEC"
BAT = EC + ".BAT0"
RENAMES = {
    BAT + "._STA": "XSTA", BAT + "._BIX": "XBIX", BAT + "._BST": "XBST",
    "_SB_.AC0_._PSR": "XPSR", EC + ".LIDV": "XLID",
    "_SB_.PC00.LPCB.PS2K._STA": "XSTA",
}
# Bit offsets in ECW1, including both lid bits.
FIELDS = {"LDET": (0x400, 1), "LDST": (0x401, 1), "EPWS": (0x408, 8),
          "EB0S": (0x410, 8), "B0VL": (0x490, 16), "B0RC": (0x4A0, 16),
          "B0FC": (0x4B0, 16), "B0ST": (0x4C0, 16), "B0CC": (0x4D0, 16),
          "B0DC": (0x510, 16), "B0DV": (0x520, 16), "B0CT": (0x550, 16)}


def namespace(output):
    if "AE_" in output or "Error" in output or "Namespace node count:" not in output:
        raise ValueError("ACPICA load failed or incomplete namespace")
    stack, nodes = [], {}
    for line in output.splitlines():
        match = re.fullmatch(r"\s*(\d+)\s+(\w{4})\s+(\w+)\s+0x[\da-fA-F]+\s+([\dA-Fa-f]+)\s*(.*)", line)
        if not match:
            continue
        depth, name, kind, owner, detail = match.groups()
        level = int(depth)
        if level > len(stack):
            raise ValueError("incomplete ACPICA scope")
        stack[level:] = [name]
        path = ".".join(stack)
        if path in nodes:
            raise ValueError("duplicate object " + path)
        nodes[path] = (kind, int(owner, 16), detail)
    if re.findall(r"Namespace node count: (\d+)", output) != [str(len(nodes))]:
        raise ValueError("ACPICA namespace count mismatch")
    return nodes


def verify(nodes):
    def require(path, kind):
        if path not in nodes or nodes[path][:2] != (kind, 1):
            raise ValueError(f"expected one DSDT {kind} at {path}")
        return nodes[path][2]

    for path, new in RENAMES.items():
        parent = path.rsplit(".", 1)[0]
        require(parent, "Device")
        if parent + "." + new in nodes:
            raise ValueError("rename destination exists at " + parent + "." + new)
        if not require(path, "Method").startswith("Args 0 "):
            raise ValueError("expected zero arguments at " + path)
    for scope, names in (
        (BAT, "B1B2 XATW"),
        (EC, "ECRB LDE8 LDS8 EPW8 EB08 VL00 VL01 RC00 RC01 FC00 FC01 "
             "ST00 ST01 CC00 CC01 DC00 DC01 DV00 DV01 CT00 CT01"),
    ):
        for name in names.split():
            if scope + "." + name in nodes:
                raise ValueError("SSDT-BAT0 object already exists: " + scope + "." + name)
    require(EC + ".ECAV", "Integer")
    require(BAT + ".DVOT", "Integer")
    region = require(EC + ".ECW1", "Region")
    if not re.fullmatch(r"\[EmbeddedControl\] Addr 0+ Len 0*100", region):
        raise ValueError("unexpected ECW1 region")
    ecw1_regions = [
        p for p, (k, _, _) in nodes.items()
        if k == "Region" and p.rsplit(".", 1)[-1] == "ECW1"
    ]
    if ecw1_regions != [EC + ".ECW1"]:
        raise ValueError("ambiguous ECW1 regions in namespace")
    for name, expected in FIELDS.items():
        detail = require(EC + "." + name, "RegionField")
        match = re.match(r"Rgn \[ECW1\] Off (\w+) Len (\w+) ", detail)
        if not match or tuple(int(v, 16) for v in match.groups()) != expected:
            raise ValueError("unexpected ECW1 field " + name)


def check(path):
    data = path.read_bytes()
    if (len(data) < 36 or data[:4] != b"DSDT" or sum(data) % 256
            or len(data) != int.from_bytes(data[4:8], "little")):
        raise ValueError("invalid DSDT header/length/checksum")
    output = subprocess.check_output(
        ["acpiexec", "-dt", "-l", "-b", "namespace", path.resolve()],
        stderr=subprocess.STDOUT, text=True, timeout=30)
    if path.read_bytes() != data:
        raise ValueError("DSDT changed during inspection")
    verify(namespace(output))
    return hashlib.sha256(data).hexdigest()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("dsdt", type=Path)
    try:
        print("DSDT SHA-256", check(parser.parse_args().dsdt))
    except (ValueError, OSError, subprocess.SubprocessError) as error:
        parser.error(str(error))
    for method, target in RENAMES.items():
        print(f"{method} -> {target}: 1 scoped declaration")
    print("Namespace only. OpenCore Find bytes and boot readiness remain unverified.")
