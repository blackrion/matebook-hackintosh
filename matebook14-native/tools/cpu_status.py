"""Read-only replacement for mtl-cpu status, with the current boot's APIC map."""

import plistlib
import subprocess


def apic_map(tree):
    nodes = tree[0]["IORegistryEntryChildren"]
    pairs = sorted((node["processor-number"], node["processor-lapic"]) for node in nodes)
    if not pairs or any(len(set(column)) != len(pairs) for column in zip(*pairs)):
        raise ValueError("missing or duplicate CPU identity")
    return pairs


if __name__ == "__main__":
    subprocess.run(["sysctl", "machdep.cpu.brand_string", "hw.logicalcpu",
                    "hw.physicalcpu", "hw.nperflevels", "kern.sched"], check=True)
    tree = subprocess.check_output(["ioreg", "-p", "IODeviceTree", "-r", "-n", "cpus",
                                    "-a", "-l"])
    pairs = apic_map(plistlib.loads(tree))
    if len(pairs) != int(subprocess.check_output(["sysctl", "-n", "hw.logicalcpu"])):
        raise SystemExit("incomplete IODeviceTree CPU map")
    for cpu, apic in pairs:
        print(f"macOS CPU {cpu} -> APIC {apic}")
