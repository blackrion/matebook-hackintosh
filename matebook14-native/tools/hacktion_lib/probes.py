"""Fingerprint, build and run isolated benchmark probes."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import subprocess
import sys

import probe_manifest as probes
from .paths import NATIVE_REPO, ROOT, TOOLS, _guard_output_path

def _probe_digest(src: Path) -> str:
    # Clang follows nested #include and Objective-C #import with the actual flags.
    compiler = probes.compiler_args(src)
    version = subprocess.check_output([compiler[0], "--version"], text=True, cwd=NATIVE_REPO)
    deps = subprocess.check_output([*compiler, "-MM", "-MT", "probe", src],
                                   text=True, cwd=NATIVE_REPO)
    command = list(map(str, probes.compile_command(src, Path(probes.product(src)))))
    digest = hashlib.sha256(json.dumps([version, command]).encode())
    paths = shlex.split(deps.split(":", 1)[1].replace("\\\n", " ").replace("$$", "$"))
    # -MM skips inactive branches (e.g. NVMTL_PIXEL_PROBE). Include their
    # existing quoted inputs as well, without requiring optional headers.
    pending = [NATIVE_REPO / name for name in paths]
    inputs = {}
    while pending:
        path = pending.pop().resolve()
        if path in inputs:
            continue
        data = path.read_bytes()
        inputs[path] = hashlib.sha256(data).digest()
        for name in re.findall(rb'^\s*#\s*(?:include|import)\s*"([^"\n]+)"', data, re.M):
            header = path.parent / os.fsdecode(name)
            if header.is_file():
                pending.append(header)
    for path in sorted(inputs):
        digest.update(os.fsencode(path) + b"\0" + inputs[path])
    return digest.hexdigest()


def _cached_native_probe(src: Path, cache_dir: Path) -> tuple[int, Path]:
    cache_dir.mkdir(parents=True, exist_ok=True)
    try:
        digest = _probe_digest(src)
    except (OSError, subprocess.CalledProcessError) as exc:
        print(f"cannot fingerprint {src}: {exc}", file=sys.stderr)
        return 1, cache_dir / probes.product(src)
    exe = cache_dir / f"{probes.product(src)}-{digest}"
    if exe.is_file() and os.access(exe, os.X_OK):
        return 0, exe
    tmp_out = cache_dir / f".{src.stem}-{digest}-{os.getpid()}"
    rc = subprocess.run(probes.compile_command(src, tmp_out), cwd=NATIVE_REPO).returncode
    if rc != 0:
        tmp_out.unlink(missing_ok=True)
        return rc, exe
    os.replace(tmp_out, exe)
    return 0, exe


def cmd_bench(args: argparse.Namespace) -> int:
    rc = 0
    cache_dir = _guard_output_path(ROOT / ".devtools/bench-bin", "probe cache", forbid_active_repos=True)
    if args.target in ("scheduler", "qos", "all"):
        rc |= subprocess.run(
            [sys.executable, "-B", "tools/perf-suite/scheduler_qos_bench.py", "--quick", "--json"],
            cwd=str(NATIVE_REPO),
        ).returncode
    if args.target in ("memory", "all"):
        for key in ("memory", "gpu"):
            c_rc, exe = _cached_native_probe(TOOLS / probes.source_path(key), cache_dir)
            rc |= c_rc or subprocess.run([str(exe), "--quick", "--json"], cwd=str(NATIVE_REPO)).returncode
    if args.target in ("pixel", "all"):
        c_rc, exe = _cached_native_probe(TOOLS / probes.source_path("pixel"), cache_dir)
        rc |= c_rc or subprocess.run([str(exe), "--quick", "--json"], cwd=str(NATIVE_REPO)).returncode
    if args.target in ("audio", "all"):
        c_rc, exe = _cached_native_probe(TOOLS / probes.source_path("audio"), cache_dir)
        rc |= c_rc or subprocess.run([str(exe), "--quick", "--json"], cwd=str(NATIVE_REPO)).returncode
    if args.target == "startup":
        if not args.gui:
            print("startup requires --gui to present a Metal window", file=sys.stderr)
            return 2
        c_rc, exe = _cached_native_probe(TOOLS / probes.source_path("startup"), cache_dir)
        rc |= c_rc or subprocess.run([str(exe), "--startup"], cwd=str(NATIVE_REPO)).returncode
    if args.target in ("display", "all"):
        c_rc, exe = _cached_native_probe(TOOLS / probes.source_path("drag"), cache_dir)
        flag = "--quick" if args.gui else "--headless-check"
        rc |= c_rc or subprocess.run([str(exe), flag], cwd=str(NATIVE_REPO)).returncode
    return 1 if rc else 0
