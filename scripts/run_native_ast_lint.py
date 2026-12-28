#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Scan native C/C++ sources with ast-grep. Objective-C belongs to Clang SA."""
import argparse
import json
from pathlib import Path
import shutil
import subprocess
import sys
import time

sys.dont_write_bytecode = True
from gen_native_cdb import MODULES, ROOT, kernel

RULES = Path(__file__).with_name("native_ast_rules.yml")
SUFFIXES = (".c", ".cpp", ".h", ".hpp")


def targets(paths):
    files = set()
    for path in paths:
        if not path.exists():
            raise FileNotFoundError(path)
        for p in path.rglob("*") if path.is_dir() else [path]:
            if p.suffix not in SUFFIXES or p.is_symlink() or not p.is_file():
                continue
            if any(d.startswith((".", "build")) for d in p.relative_to(path).parts[:-1]):
                continue
            files.add(p.absolute())
    return sorted(files)


def is_kernel(path):
    # Standalone fixtures exercise all rules. Classify headers like adjacent units.
    if not path.is_relative_to(ROOT) or path.relative_to(ROOT).parts[0] not in MODULES:
        return True
    return kernel(path.relative_to(ROOT).with_suffix(".cpp"))


def scan(tool, files):
    if not files:
        return []
    template = RULES.read_text()
    c_rules = "\n".join(line for line in template.splitlines() if not line.endswith("# Cpp only"))
    rules = c_rules.replace("LANG", "C") + "\n---\n" + template.replace("LANG", "Cpp")
    result = subprocess.run([tool, "scan", "--inline-rules", rules, "--json=compact",
                             "--warning", "--", *files], capture_output=True, text=True)
    if result.returncode or result.stderr.strip():
        raise RuntimeError(result.stderr.strip() or f"ast-grep exited {result.returncode}")
    findings = []
    for match in json.loads(result.stdout):
        path = Path(match["file"])
        rule = match["ruleId"].rsplit("-", 1)[0]
        if rule.startswith("kernel-") and not is_kernel(path):
            continue
        start = match["range"]["start"]
        name = str(path.relative_to(ROOT) if path.is_relative_to(ROOT) else path)
        findings.append(dict(file=name, line=start["line"]+1, column=start["column"]+1,
                             rule=rule, message=match["message"]))
    return sorted(findings, key=lambda f: (f["file"], f["line"], f["column"], f["rule"]))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("paths", nargs="*", type=Path, help="override native directories for fixtures")
    parser.add_argument("--strict", action="store_true", help="also fail if ast-grep is missing")
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args()
    start = time.perf_counter()
    tool = shutil.which(str(Path.home()/".local/bin/ast-grep")) or shutil.which("ast-grep")
    findings = []
    count = 0
    reason = ""
    if not tool:
        status = "ERROR" if args.strict else "SKIP"
        reason = "ast-grep missing, install it in ~/.local/bin or PATH"
    else:
        try:
            files = targets(args.paths or [ROOT/m for m in MODULES])
            findings = scan(tool, files)
            count = len(files)
            status = "FAIL" if findings else "PASS"
        except (OSError, RuntimeError, ValueError) as exc:
            status, reason = "ERROR", str(exc)
    ms = round((time.perf_counter()-start)*1000, 1)
    if args.json:
        print(json.dumps(dict(status=status, files=count, elapsed_ms=ms, violations=len(findings),
                              findings=findings, reason=reason)))
    else:
        for f in findings:
            print("{file}:{line}:{column} [{rule}] {message}".format(**f))
        print(f"{status} native AST lint: {reason or f'{count} files, {len(findings)} violations'} ({ms} ms)")
    return int(status in ("FAIL", "ERROR"))


if __name__ == "__main__":
    sys.exit(main())
