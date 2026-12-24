"""Gate subprocess output and fastbuild invocation."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

from .paths import FASTBUILD, INTELXE_REPO, NATIVE_REPO, ROOT, _guard_output_path, _resolve_caller_path

def cmd_gate(args: argparse.Namespace) -> int:
    fast = bool(getattr(args, "fast", False))
    if args.offline or args.live or fast:
        if args.json_out or args.evidence or args.quick or args.mode == "signoff":
            print("Use --offline, --live, or --fast alone for the eight-dimension gate.", file=sys.stderr)
            return 2
        flag = "--offline" if args.offline else ("--fast" if fast else "--live")
        return subprocess.call([sys.executable, "-B", str(NATIVE_REPO / "tools/perf-suite/native_mac_gate.py"), flag])
    gate_script = NATIVE_REPO / "tools/perf-suite/ui_smoothness_6layer.py"
    if not gate_script.is_file():
        print(f"ERROR: missing {gate_script}", file=sys.stderr)
        return 1
    caller_cwd = Path.cwd()
    ev_path = _resolve_caller_path(args.evidence, caller_cwd) if args.evidence else None
    out_path: Path | None = None
    if args.json_out:
        try:
            out_path = _guard_output_path(
                _resolve_caller_path(args.json_out, caller_cwd),
                "--json output",
                forbid_active_repos=True,
                input_path=ev_path,
            )
        except ValueError as exc:
            print(f"ERROR: {exc}", file=sys.stderr)
            return 2

    cmd = [sys.executable, "-B", str(gate_script), "--mode", args.mode]
    if args.quick:
        cmd.append("--quick")
    if out_path is not None:
        cmd.append("--json")
    if ev_path is not None:
        cmd += ["--evidence", str(ev_path)]

    cp = subprocess.run(cmd, cwd=str(NATIVE_REPO), capture_output=(out_path is not None), text=True)
    if out_path is not None:
        raw = (cp.stdout or "").strip()
        try:
            parsed = json.loads(raw) if raw else None
        except json.JSONDecodeError:
            parsed = None
        if not isinstance(parsed, dict):
            if cp.stderr:
                sys.stderr.write(cp.stderr)
            print("ERROR: gate subprocess did not emit valid JSON; output file left untouched.", file=sys.stderr)
            return cp.returncode or 1
        out_path.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.NamedTemporaryFile(
            "w", encoding="utf-8", dir=str(out_path.parent), prefix=".hacktion-gate-", delete=False
        ) as tf:
            tf.write(raw + "\n")
            tmp_name = tf.name
        os.replace(tmp_name, out_path)
        print(raw)
    return cp.returncode


def cmd_build(args: argparse.Namespace) -> int:
    caller_cwd = Path.cwd()
    alias = {"fb": "IntelXeFB", "xe": "IntelXe", "nmx": "NMX"}
    only = alias.get(args.only, args.only)
    default_dir = ROOT / (".devtools/build-plugin" if only == "plugin" else ".devtools/build")
    raw_out = _resolve_caller_path(args.output, caller_cwd) if args.output else default_dir.resolve()
    try:
        out_dir = _guard_output_path(raw_out, "--output directory", forbid_active_repos=True)
    except ValueError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 2
    env = {**os.environ, "FASTBUILD_OUT": str(out_dir), "OUT": str(out_dir)}
    rc = 0
    if only == "plugin":
        env.setdefault("NVMTL_SYMLINK_RUNTIME", "1")
        cmd = [str(FASTBUILD), "--output", str(out_dir), "bash", str(INTELXE_REPO / "nullmoth/build/build-intelxe.sh"), "plugin-only"]
        return subprocess.run(cmd, cwd=str(ROOT), env=env).returncode
    if only in ("IntelXeFB", "IntelXe", "all"):
        cmd = [str(FASTBUILD), sys.executable, str(INTELXE_REPO / "kernel/IntelXe/build.py"), "--output", str(out_dir)]
        if only != "all":
            cmd += ["--only", only]
        rc = subprocess.run(cmd, cwd=str(ROOT), env=env).returncode
        if rc != 0:
            return rc
    if only in ("NMX", "all"):
        cmd = [str(FASTBUILD), "bash", str(INTELXE_REPO / "nullmoth/build/build-intelxe.sh"), "kexts"]
        rc = subprocess.run(cmd, cwd=str(ROOT), env=env).returncode
    return rc
