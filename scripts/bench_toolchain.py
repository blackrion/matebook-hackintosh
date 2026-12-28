#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Offline native profile. JSON on stdout, compact human report on stderr."""
import argparse
from collections import Counter
import json
from pathlib import Path
import shutil
import subprocess
import sys
import time

from gen_native_cdb import DB, ROOT, MODULES


def cache_rates(raw):
    stats = {k: int(v) for k, v in map(str.split, raw.splitlines())}
    direct = stats["direct_cache_hit"]
    hits = direct + stats["preprocessed_cache_hit"]
    total = hits + stats["cache_miss"]

    def pct(n, d):
        return round(100*n/d, 2) if d else None

    return dict(cacheable=total, hit_pct=pct(hits, total), direct_pct=pct(direct, total),
                direct_share_of_hits_pct=pct(direct, hits))


def worktrees(raw):
    count = sum(row.startswith(b"worktree ") for row in raw.split(b"\0"))
    return dict(count=count, warning="超过 15 个工作树，请检查并清理闲置工作树" if count > 15 else "")


def measure(*cmd):
    start = time.perf_counter()
    result = subprocess.run(cmd, cwd=ROOT, text=True, capture_output=True)
    row = dict(ms=round((time.perf_counter()-start)*1000, 1), exit=result.returncode)
    if result.returncode:
        row["error"] = (result.stdout+result.stderr)[-2000:]
    return row, result.stdout


def last_analysis(path):
    try:
        report = json.loads(path.read_text())
        if report.get("checkout") != str(ROOT):
            return "unknown"
        result = report["checks"]["analyzer"]
        metrics = result.get("metrics", {})
        return (f"{result['status']} @ {report['utc']} "
                f"warnings={metrics.get('warnings', '?')} skipped={len(metrics.get('skipped', {}))}")
    except (OSError, ValueError, KeyError, TypeError, AttributeError):
        return "unknown"


def summary(entries, trees, cache, ast, gate, report):
    counts = Counter(Path(e["file"]).parts[0] for e in entries)
    print("CDB", " ".join(f"{mod}={counts[mod]}" for mod in MODULES))
    print(f"AST {ast.get('scan_ms', ast['ms'])} ms violations={ast.get('violations', '?')} exit={ast['exit']}")
    analyzer = report.get("checks", {}).get("analyzer", {})
    print("Clang SA gate", analyzer.get("status", "not run"), analyzer.get("reason", ""))
    print("Clang SA last full", last_analysis(Path("/tmp/native-platform-audit/FULL_NATIVE_STATUS.json")))
    hit = cache.get("hit_pct")
    print("ccache", "n/a" if hit is None else f"{hit:.2f}%", "worktrees", trees["count"], trees["warning"])
    print("--gate", report.get("status", "unknown"), f"{gate['ms']/1000:.2f}s")
    return int(bool(ast["exit"] or gate["exit"] or report.get("status") != "passed"
                    or any(not counts[m] for m in MODULES)))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--summary", action="store_true", help="show live gate and last full analysis")
    args = parser.parse_args()
    ast, raw = measure(sys.executable, "-B", "scripts/run_native_ast_lint.py", "--strict", "--json")
    if raw:
        lint = json.loads(raw)
        ast.update(files=lint["files"], scan_ms=lint["elapsed_ms"], violations=lint["violations"])
    if not args.summary:
        fast, _ = measure("./hacktion", "native", "--fast")
        changed, log = measure("./hacktion", "native", "--changed")
        changed["no_changes"] = "No native changes" in log.splitlines()
        changed["skips"] = [line for line in log.splitlines() if "::warning::" in line]
    trees = worktrees(subprocess.check_output(["git", "worktree", "list", "--porcelain", "-z"], cwd=ROOT))
    entries = json.loads(DB.read_text()) if DB.exists() else []
    files = {e["file"] for e in entries}
    cache = {}
    if shutil.which("ccache"):
        stats = subprocess.run(["ccache", "--print-stats"], capture_output=True, text=True)
        if not stats.returncode:
            cache = cache_rates(stats.stdout)
    if args.summary:
        gate, output = measure("./hacktion", "native", "--gate", "--json")
        return summary(entries, trees, cache, ast, gate, json.loads(output or "{}"))
    data = dict(ccache=cache or None, worktrees=trees, commands=len(entries), files=len(files),
                native_files=sum(Path(f).parts[0] in MODULES for f in files),
                ast=ast, fast=fast, changed=changed)
    print(json.dumps(data, ensure_ascii=False))
    def show(*args):
        print(*args, file=sys.stderr)

    show("ccache cumulative % (cacheable denominator)  hit", cache.get("hit_pct"),
         "direct", cache.get("direct_pct"))
    show("compile_commands files", len(files), "native", data["native_files"],
         "worktrees", trees["count"], trees["warning"])
    show("check          ms  exit  details")
    for key, detail in (("ast", f"{ast.get('files')} files"), ("fast", ""),
                        ("changed", "no changes" if changed["no_changes"] else " ".join(changed["skips"]))):
        row = data[key]
        ms = row.get("scan_ms", row["ms"])
        show(f"{key:9} {ms:7.1f}  {row['exit']:4}  {detail}")
        if row["exit"]:
            show(row["error"])
    return int(any(row["exit"] for row in (ast, fast, changed)) or not entries)


if __name__ == "__main__":
    sys.exit(main())
