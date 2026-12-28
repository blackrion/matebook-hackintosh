#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Run Apple Clang Static Analyzer on native IOKit translation units."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import re
import subprocess
import sys

sys.dont_write_bytecode = True
from gen_native_cdb import DB, ROOT, MODULES, kernel, missing_dependency, protocol_c, sources

CHECKERS = "osx.OSObjectRetainCount,optin.osx.OSObjectCStyleCast"


def analyze(entry):
    file = entry["file"]
    cmd = ["xcrun", "clang" if file.endswith((".m", ".c")) else "clang++", "--analyze",
           "-Xanalyzer", "-analyzer-output=text"]
    if kernel(Path(file)):
        cmd += ["-Xanalyzer", "-analyzer-checker=" + CHECKERS]
    args = entry["arguments"][1:]
    result = subprocess.run(cmd + [a for a in args if a != "-c"], cwd=ROOT,
                            capture_output=True, text=True)
    diagnostics = result.stdout + result.stderr
    warnings = [line for line in diagnostics.splitlines() if re.search(r"\bwarning: ", line)]
    return dict(file=file, exit_code=result.returncode, warnings=warnings, diagnostics=diagnostics)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--module", choices=MODULES, action="append",
                        help="restrict analysis to modules; explicit strict native-metal includes its C sources")
    parser.add_argument("--json", action="store_true")
    parser.add_argument("--objc", action="store_true", help="also analyze Objective-C with default checkers")
    parser.add_argument("--strict", action="store_true", help="include Objective-C, VDBOX and scheduler C, and fail on findings or analysis errors")
    args = parser.parse_args()

    def selected_unit(p):
        # Pure C Metal has no kernel, ObjC or media protocol units. An explicit
        # request must analyze it instead of reporting an empty selection.
        if args.strict and args.module and p.parts[0] == "native-metal":
            return p.suffix == ".c" or kernel(p) or p.suffix in (".m", ".mm")
        return (kernel(p) or ((args.objc or args.strict) and p.suffix in (".m", ".mm")) or
                (args.strict and protocol_c(p)))

    files = {str(p) for p in sources() if selected_unit(p)
             and (not args.module or p.parts[0] in args.module)}
    if not DB.exists():
        parser.error("run scripts/gen_native_cdb.py first")
    selected = [e for e in json.loads(DB.read_text()) if e["file"] in files]
    if not files or {e["file"] for e in selected} != files or any(
            e["directory"] != str(ROOT) or ("-mkernel" in e["arguments"]) != kernel(Path(e["file"]))
            for e in selected):
        parser.error("incomplete or stale database, run scripts/gen_native_cdb.py")
    skipped = {e["file"]: missing_dependency(Path(e["file"]), e["arguments"]) for e in selected
               if not kernel(Path(e["file"]))}
    skipped = {k: v for k, v in skipped.items() if v}
    selected = [e for e in selected if e["file"] not in skipped]
    with ThreadPoolExecutor(max_workers=4) as pool:
        results = list(pool.map(analyze, selected))
    errors = sum(r["exit_code"] != 0 for r in results)
    warnings = sum(len(r["warnings"]) for r in results)
    modules = {}
    for module in sorted({Path(f).parts[0] for f in files}):
        units = [r for r in results if Path(r["file"]).parts[0] == module]
        modules[module] = dict(units=len(units), warnings=sum(len(r["warnings"]) for r in units),
                               errors=sum(r["exit_code"] != 0 for r in units),
                               skipped=sum(Path(f).parts[0] == module for f in skipped))
    failed = bool(errors or (args.strict and warnings))
    if args.json:
        print(json.dumps(dict(units=len(results), errors=errors, warnings=warnings, skipped=skipped,
                              strict=args.strict, failed=failed, modules=modules, results=results), indent=2))
    else:
        for name, reason in skipped.items():
            print(f"SKIP {name}: {reason}")
        for r in results:
            if r["diagnostics"] or r["exit_code"]:
                print(r["file"], r["diagnostics"], sep="\n")
        for name, stats in modules.items():
            print(name, "{units} units, {warnings} warnings, {errors} failed, {skipped} skipped".format(**stats))
        mode = "strict" if args.strict else "default"
        print(f"Clang SA ({mode}): {'FAIL' if failed else 'PASS'}, {len(results)} units, "
              f"{warnings} warnings, {errors} failed, {len(skipped)} skipped")
    return int(failed)


if __name__ == "__main__":
    sys.exit(main())
