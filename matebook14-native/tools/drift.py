"""Read-only inventory. Unknown means the probe did not establish an answer."""
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys

TOOLS = Path(__file__).resolve().parent
if str(TOOLS) not in sys.path:
    sys.path.insert(0, str(TOOLS))
from sysutil import amfi_relaxed_flags

ROOT = TOOLS.parent
DISPLAY = Path("/Library/Displays/Contents/Resources/Overrides/DisplayVendorID-148f/DisplayProductID-142")


def probe(*args):
    try:
        return subprocess.check_output(args, stderr=subprocess.DEVNULL, timeout=8, text=True)
    except (OSError, subprocess.SubprocessError, UnicodeError):
        return None


def loaded(text):
    entries = dict(re.findall(r"\s([\w.-]+) \(([^()\s]+)\)", text or ""))
    return entries or None


def relaxed(args):
    flags = amfi_relaxed_flags(args)
    if flags is None:
        return "unknown"
    return " ".join(flags) or "none detected"


def digest(path):
    try:
        return hashlib.sha256(path.read_bytes()).hexdigest()
    except FileNotFoundError:
        return "missing"
    except OSError:
        return "unknown"


def compare(live, expected):
    if live in ("unknown", "missing", "not loaded") or expected in ("unknown", "missing"):
        return "unverified"
    return "match" if live == expected else "drift"


def main():
    lock = json.loads((ROOT / "drivers/integrations/dependencies.lock.json").read_text())
    kexts = loaded(probe("kmutil", "showloaded"))

    def version(bundle):
        return "unknown" if kexts is None else kexts.get(bundle, "not loaded")

    for node in ("PNLF", "IntelXePanelParameters"):
        tree = probe("ioreg", "-r", "-n", node, "-d", "1", "-l", "-w0")
        state = "unknown" if tree is None else "not observed"
        if tree and re.search(r"\+-o " + node + r"\s+<class .+?, active,", tree):
            state = "active"
            if node == "PNLF":
                state += " APP0002" if '"APP0002"' in tree else " HID unverified"
        print(node, state)
    for bundle in ("com.flmh.FLMHHybridPM", "com.flmh.FLMHPlatform", "com.dhinakg.AMFIPass"):
        print(bundle, version(bundle))
    print("AMFI relaxation flags", relaxed(probe("sysctl", "-n", "kern.bootargs")))
    live = digest(DISPLAY)
    source = digest(ROOT / "board/flmh-2024/display/DisplayProductID-142.plist")
    print(f"Display SHA-256 live={live} source={source} [{compare(live, source)}]")
    for name in ("Lilu", "VirtualSMC"):
        current = version("as.vit9696." + name)
        expected = lock[name]["revision"]
        print(f"{name} live={current} lock={expected} [{compare(current, expected)}]")


if __name__ == "__main__":
    main()
