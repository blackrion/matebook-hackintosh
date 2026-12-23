"""Read-only inventory. Unknown means the probe did not establish an answer."""
import hashlib
import json
from pathlib import Path
import re
import subprocess

ROOT = Path(__file__).resolve().parents[1]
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
    if args is None:
        return "unknown"
    flags = []
    for word in args.split():
        key, _, value = word.partition("=")
        if key in ("amfi", "amfi_get_out_of_my_way", "amfi_allow_any_signature",
                   "amfi_unrestrict_task_for_pid"):
            try:
                number = int(value, 0)
            except ValueError:
                return "unknown"
            if key == "amfi":
                number &= 0x83
            if number:
                flags.append(word)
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
