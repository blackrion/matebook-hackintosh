#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Run Apple Clang Static Analyzer on native modules using their build flags."""
import argparse
from concurrent.futures import ThreadPoolExecutor
from functools import lru_cache
import json
import os
from pathlib import Path
import plistlib
import re
import shutil
import subprocess
import sys
import tempfile
from xml.parsers.expat import ExpatError

sys.dont_write_bytecode = True
from gen_native_cdb import DB, ROOT, MODULES, kernel, missing_dependency, sources

CHECKERS = "osx.OSObjectRetainCount,optin.osx.OSObjectCStyleCast"


@lru_cache(maxsize=2)
def compiler_path(name):
    return subprocess.check_output(["xcrun", "--find", name], text=True).strip()


def clean_report(compiler, args):
    # Text-only analysis produces no object for ccache. Accept only a complete,
    # empty Clang report. Rerun every other case in text mode for diagnostic notes.
    cache = shutil.which("ccache")
    if not cache or os.getenv("HACKTION_NO_CCACHE") == "1" or os.getenv("CCACHE_DISABLE"):
        return False
    with tempfile.TemporaryDirectory(prefix="hacktion-sa-") as tmp:
        report = Path(tmp)/"analysis.plist"
        # Include branches guarded by __clang_analyzer__ during preprocessing too.
        cmd = [cache, compiler_path(compiler), "--analyze", "-D__clang_analyzer__=1",
               "-Xanalyzer", "-analyzer-output=plist", *args, "-o", report]
        result = subprocess.run(cmd, cwd=ROOT, capture_output=True,
                                env=dict(os.environ, CCACHE_SLOPPINESS=""))
        if result.returncode or result.stdout or result.stderr:
            return False
        try:
            data = plistlib.loads(report.read_bytes())
        except (OSError, ValueError, plistlib.InvalidFileException, ExpatError):
            return False
        return isinstance(data, dict) and bool(data.get("clang_version")) and data.get("diagnostics") == []


def analyze(entry):
    file = entry["file"]
    compiler = "clang" if file.endswith((".m", ".c")) else "clang++"
    args = [a for a in entry["arguments"][1:] if a != "-c"]
    if kernel(Path(file)):
        args = ["-Xanalyzer", "-analyzer-checker=" + CHECKERS, *args]
    if clean_report(compiler, args):
        return dict(file=file, exit_code=0, warnings=[], diagnostics="")
    cmd = ["xcrun", compiler, "--analyze", "-Xanalyzer", "-analyzer-output=text", *args]
    result = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True)
    diagnostics = result.stdout + result.stderr
    warnings = [line for line in diagnostics.splitlines() if re.search(r"\bwarning: ", line)]
    return dict(file=file, exit_code=result.returncode, warnings=warnings, diagnostics=diagnostics)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--module", choices=MODULES, action="append",
                        help="restrict analysis to the selected modules")
    parser.add_argument("--json", action="store_true")
    parser.add_argument("--objc", action="store_true", help="also analyze Objective-C with default checkers")
    parser.add_argument("--strict", action="store_true", help="analyze all native units and fail on findings or analysis errors")
    args = parser.parse_args()

    files = {str(p) for p in sources() if (not args.module or p.parts[0] in args.module)
             and (args.strict or kernel(p) or (args.objc and p.suffix in (".m", ".mm")))}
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
    with ThreadPoolExecutor(max_workers=min(6, os.cpu_count() or 1)) as pool:
        results = list(pool.map(analyze, selected))
    errors = sum(r["exit_code"] != 0 for r in results)
    warnings = sum(len(r["warnings"]) for r in results)
    modules = {}
    for module in sorted({Path(f).parts[0] for f in files}):
        units = [r for r in results if Path(r["file"]).parts[0] == module]
        modules[module] = dict(units=len(units), warnings=sum(len(r["warnings"]) for r in units),
                               errors=sum(r["exit_code"] != 0 for r in units),
                               skipped=sum(Path(f).parts[0] == module for f in skipped))
    failed = bool(errors or (args.strict and (warnings or any(not m["units"] for m in modules.values()))))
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
