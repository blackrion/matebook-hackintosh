#!/usr/bin/env python3
"""Build a compact, verified SPVPACK1 from a trusted pack and NVMTL probe logs.

Each new process validates the entire mapped file. Keep *all* library indices,
including external references and unobserved function names, but only ship
compiled payloads and argument metadata for observed entry points. Everything
else stays on the driver's normal lazy path. No driver code is loaded.
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import sys

TOOLS = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(TOOLS), str(TOOLS.parents[1] / "intelxe-mtl/user/tools")]
from hacktion_lib.paths import _guard_output_path
import spvpack_tool as pack


def observed_names(lines):
    # The driver can rate-limit these diagnostics. A missing name only
    # defers translation. Never key code by the name or match by prefix.
    pattern = re.compile(r'NVMTL: (?:newFunctionWithDescriptor: "|newFunctionWithName:constantValues: "'
                         r'|newComputePipelineStateWithFunction: |(?:fc cache|fc spec|variant cache): (?:HIT|hit|miss) )'
                         r'([^"\s]+)')
    return {m[1] for line in lines if (m := pattern.search(line))}


def compact(data, names):
    manifest = pack.verify(data)
    _, _, _, _, nl, ne, lo, eo, _, _, nvpc, _ = pack.HEADER.unpack_from(data)
    libs, entries, retained = {}, {}, set()
    for i in range(ne):
        key, stage, grid, _, flags, maximum, static, *s = pack.ENTRY.unpack_from(data, eo + i*pack.ENTRY.size)
        if not flags & pack.COMPLETE:
            continue
        refl = data[s[3]:s[3]+s[4]]
        name = json.loads(refl).get("entry_point")
        if name in names:
            retained.add(name)
            entries[key, stage] = (grid, flags, maximum, static, data[s[0]:s[0]+s[1]],
                                   refl, data[s[6]:s[6]+s[7]])
    if not entries:
        raise ValueError("no observed complete entries in this pack")
    for i in range(nl):
        key, _, off, length, _ = pack.LIB.unpack_from(data, lo + i*pack.LIB.size)
        rec = json.loads(data[off:off+length])
        args = rec.pop("arg_meta", {})
        selected = {k: v for k, v in args.items() if k in retained}
        if selected:
            rec["arg_meta"] = selected
        libs[key] = rec
    image = pack.archive(libs, entries, manifest["translator_tag"], nvpc)
    info = pack.verify(image, manifest["translator_tag"])
    return image, dict(info, input_bytes=len(data), output_bytes=len(image), spvpack_sha256=pack.sha(image).hex(),
                       retained=sorted(retained), unmatched=sorted(names - retained))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("--log-dir", type=Path, required=True, help="log_dir from bench_metal_first_frame.py --logs")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    try:
        output = _guard_output_path(args.output, "profile pack", forbid_active_repos=True, input_path=args.source)
        if output.suffix != ".spvpack":
            raise ValueError("expected a .spvpack output")
        names = set()
        for log in sorted(args.log_dir.glob("*.log")):
            if log.is_file() and not log.is_symlink():
                with log.open(errors="replace") as lines:
                    names.update(observed_names(lines))
        data = pack.read_bounded(args.source, pack.LIMIT)
        image, info = compact(data, names)
        pack.atomic_write(output, image)
        print(json.dumps(info, indent=2, sort_keys=True))
    except (OSError, ValueError) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    main()
