# SPDX-License-Identifier: MIT
"""Join exact loaded bundle IDs and board source paths with the reviewed ledger."""
from collections import Counter
import json
from pathlib import Path
import re
import subprocess

BASE = Path(__file__).resolve().parents[1]
ACPI = BASE.parent / "matebook14-native/board/flmh-2024/acpi"


def loaded(text):
    result = {}
    for line in text.splitlines():
        fields = line.split()
        if not fields or not fields[0].isdigit():
            continue
        if len(fields) < 7 or not fields[6].startswith("("):
            raise ValueError("unexpected kextstat format")
        if not fields[5].startswith("com.apple."):
            result[fields[5]] = fields[6].strip("()")
    return result


def rules():
    result = {}
    for line in (BASE/"README.md").read_text().splitlines():
        if re.match(r"^\| [ABC] \|", line):
            group, key, boundary = map(str.strip, line.strip("|").split("|"))
            if key in result or not boundary:
                raise ValueError(key)
            result[key] = (group, boundary)
    return result


def classify(items, mapping):
    rows = []
    for key, version in sorted(items.items()):
        group, boundary = mapping.get(key, ("?", "新增，须人工复核"))
        rows.append(dict(key=key, version=version, group=group, boundary=boundary))
    return dict(counts=Counter(r["group"] for r in rows), entries=rows)


if __name__ == "__main__":
    kexts = loaded(subprocess.check_output(["kextstat"], text=True, timeout=30))
    tables = {str(p.relative_to(ACPI)): None for p in ACPI.rglob("SSDT-*.dsl")}
    if not tables or not kexts:
        raise SystemExit("missing FLMH source or loaded extensions")
    mapping = rules()
    report = dict(loaded=classify(kexts, mapping), source=classify(tables, mapping),
                  absent=sorted(mapping.keys() - kexts.keys() - tables.keys()))
    print(json.dumps(report, ensure_ascii=False, indent=2))
    if any("?" in report[k]["counts"] for k in ("loaded", "source")):
        raise SystemExit("unclassified items in ledger")
