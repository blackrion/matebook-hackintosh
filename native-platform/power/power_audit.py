# SPDX-License-Identifier: MIT
"""Read-only IOService snapshot. Never persist the full registry."""
import json
import plistlib
import re
import subprocess
import time
from datetime import datetime

CHILDREN = "IORegistryEntryChildren"
CLASS = "IOObjectClass"
NAME = "IORegistryEntryName"


def run(*args):
    return subprocess.check_output(args, text=True, timeout=45)


def registry():
    root = plistlib.loads(subprocess.check_output(["ioreg", "-alw0"], timeout=45))
    return root if isinstance(root, list) else [root]


def walk(nodes, path=()):
    for node in nodes:
        here = path + (node.get(NAME, "?") + "@" + node.get("IORegistryEntryLocation", ""),)
        yield node, here
        yield from walk(node.get(CHILDREN, []), here)


def driver(node):
    bundle = node.get("CFBundleIdentifier")
    origin = "unknown" if not bundle else ("Apple" if bundle.startswith("com.apple.") else "third-party")
    return dict(service=node.get(CLASS), user_class=node.get("IOUserClass"),
                bundle=bundle, origin=origin, pm=node.get("IOPowerManagement"))


def hexid(value):
    if isinstance(value, bytes):
        value = int.from_bytes(value, "little")
    return f"{value:04x}" if isinstance(value, int) else "????"


def exposed(node):
    return {k: v for k, v in node.items()
            if re.search(r"aspm|l1[._ ]?s[su]|l1[._][12]|d3|suspend|remote.?wake", k, re.I)}


def devices(roots):
    pci, usb = [], []
    for n, path in walk(roots):
        children = n.get(CHILDREN, [])
        if n.get(CLASS) == "IOPCIDevice":
            bindings = []
            for child in children:
                bindings.append(driver(child))
                if child.get(CLASS) == "IOPCIEDeviceWrapper":
                    bindings.extend(map(driver, child.get(CHILDREN, [])))
            pci.append(dict(path="/".join(path), vid_did=hexid(n.get("vendor-id")) + ":" +
                            hexid(n.get("device-id")), pm=n.get("IOPowerManagement"),
                            exposed=exposed(n), services=bindings))
        elif n.get(CLASS) == "IOUSBHostDevice":
            location = n.get("locationID")
            interfaces = []
            for i in children:
                if i.get(CLASS) == "IOUSBHostInterface":
                    interfaces.append(dict(number=i.get("bInterfaceNumber"), code=i.get("bInterfaceClass"),
                                           exposed=exposed(i), drivers=list(map(driver, i.get(CHILDREN, [])))))
            usb.append(dict(name=n.get(NAME), port=path[-2] if len(path)>1 else None,
                            location=f"{location:08x}" if isinstance(location, int) else None,
                            vid_pid=hexid(n.get("idVendor")) + ":" + hexid(n.get("idProduct")),
                            pm=n.get("IOPowerManagement"), exposed=exposed(n), interfaces=interfaces,
                            services=[driver(c) for c in children if c.get(CLASS) != "IOUSBHostInterface"],
                            selective_suspend="unknown"))
    return pci, usb


def correlate(assertions, usb):
    rows = []
    for line in assertions.splitlines():
        if not re.search(r"\bid=\d+.*=USB\b", line):
            continue
        match = re.search(r"externaldevice\.([0-9a-fA-F]{8})\b", line)
        hits = [d for d in usb if match and d["location"] == match[1].lower()]
        rows.append(dict(assertion=line.strip(), matches=len(hits),
                         device=hits[0] if len(hits) == 1 else None))
    return rows


def residency():
    raw = run("sysctl", "-n", "debug.flmhpm.cstate_info").strip()
    return dict(raw=raw, counts={k: int(v) for k, v in re.findall(r"\b(pc\d+)=(\d+)", raw)})


def delta(a, b):
    return {k: b[k]-a[k] if k in a and k in b and b[k]>=a[k] else None
            for k in ("pc2", "pc3", "pc6", "pc7", "pc8", "pc9", "pc10")}


def audit(roots):
    pci, usb = devices(roots)
    assertions = run("pmset", "-g", "assertions")
    start = time.monotonic()
    a = residency()
    time.sleep(2)
    b = residency()
    elapsed = time.monotonic()-start
    return dict(build=run("sw_vers", "-buildVersion").strip(), timestamp=datetime.now().astimezone().isoformat(),
                pci=pci, usb=usb, usb_assertions=correlate(assertions, usb),
                preventers=[s.strip() for s in assertions.splitlines()
                            if "Prevent" in s or "sleep preventers" in s],
                policy=run("pmset", "-g").splitlines(),
                scheduler=run("sysctl", "kern.sched", "hw.nperflevels", "hw.physicalcpu",
                              "hw.logicalcpu", "hw.perflevel0", "hw.perflevel1").splitlines(),
                flmh=run("sysctl", *["debug.flmhpm."+k for k in
                         "route on merge calls rescaled rescaled_pkg rescaled_xcpm cst idle_table epp epp_bat msr_pl1 idle_diag".split()]).splitlines(),
                samples=[a, b], seconds=elapsed, delta=delta(a["counts"], b["counts"]))


def encode(obj):
    if isinstance(obj, bytes):
        return obj.hex()
    raise TypeError(type(obj).__name__)


if __name__ == "__main__":
    print(json.dumps(audit(registry()), default=encode, indent=2))
