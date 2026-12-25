"""Fingerprint, build and run isolated benchmark probes."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import threading

import probe_manifest as probes
from .paths import NATIVE_REPO, ROOT, TOOLS, _guard_output_path

_INCLUDE_RE = re.compile(rb'^\s*#\s*(?:include|import)\s*"([^"\n]+)"', re.M)
_LOCK = threading.Lock()
_COMPILER_ID_CACHE: dict[tuple[str, ...], str] = {}
_FILE_HASH_CACHE: dict[tuple[str, int, int, bytes], tuple[bytes, tuple[str, ...]]] = {}


def _stat_sig(path: str | Path) -> str:
    try:
        st = os.stat(path)
        return f"{path}:{st.st_mtime_ns}:{st.st_size}"
    except OSError:
        return f"{path}:missing"


def _compiler_cache_file() -> Path:
    return ROOT / ".devtools/cache/compiler-id.json"


def _compiler_identity(compiler_bin: str) -> str:
    resolved = shutil.which(compiler_bin) or compiler_bin
    xcode_link = ""
    try:
        xcode_link = os.readlink("/var/db/xcode_select_link")
    except OSError:
        pass
    clt_clang = "/Library/Developer/CommandLineTools/usr/bin/clang"
    key = (
        resolved,
        _stat_sig(resolved),
        _stat_sig(clt_clang),
        xcode_link,
        os.environ.get("DEVELOPER_DIR", ""),
        os.environ.get("SDKROOT", ""),
    )
    with _LOCK:
        cached = _COMPILER_ID_CACHE.get(key)
        if cached is not None:
            return cached

    sig_str = "|".join(key)
    cache_path = _compiler_cache_file()
    try:
        if cache_path.is_file():
            disk = json.loads(cache_path.read_text(encoding="utf-8"))
            if isinstance(disk, dict) and isinstance(disk.get(sig_str), str):
                version = disk[sig_str]
                with _LOCK:
                    _COMPILER_ID_CACHE[key] = version
                return version
    except (OSError, ValueError):
        pass

    version = subprocess.check_output([compiler_bin, "--version"], text=True, cwd=NATIVE_REPO)
    with _LOCK:
        _COMPILER_ID_CACHE[key] = version
    try:
        cache_path.parent.mkdir(parents=True, exist_ok=True)
        disk = {}
        if cache_path.is_file():
            try:
                loaded = json.loads(cache_path.read_text(encoding="utf-8"))
                if isinstance(loaded, dict):
                    disk = loaded
            except (OSError, ValueError):
                disk = {}
        disk[sig_str] = version
        tmp = cache_path.with_name(f".{cache_path.name}.{os.getpid()}.{threading.get_ident()}")
        tmp.write_text(json.dumps(disk, indent=2), encoding="utf-8")
        os.replace(tmp, cache_path)
    except OSError:
        pass
    return version


def _include_dirs_from_args(args: list[str], base_dir: Path) -> list[Path]:
    dirs: list[Path] = []
    it = iter(args)
    for tok in it:
        if tok in ("-I", "-isystem", "-iquote"):
            nxt = next(it, None)
            if nxt:
                p = Path(nxt)
                dirs.append(p if p.is_absolute() else (base_dir / p))
        elif tok.startswith("-I") and len(tok) > 2:
            p = Path(tok[2:])
            dirs.append(p if p.is_absolute() else (base_dir / p))
    return dirs


def _scan_file(path: Path, include_re: re.Pattern[bytes] = _INCLUDE_RE) -> tuple[bytes, tuple[str, ...]]:
    st = path.stat()
    cache_key = (str(path), st.st_mtime_ns, st.st_size, include_re.pattern)
    with _LOCK:
        cached = _FILE_HASH_CACHE.get(cache_key)
        if cached is not None:
            return cached
    data = path.read_bytes()
    h = hashlib.sha256(data).digest()
    incs = tuple(os.fsdecode(name) for name in include_re.findall(data))
    with _LOCK:
        _FILE_HASH_CACHE[cache_key] = (h, incs)
    return h, incs


def collect_local_includes(
    entry_paths: list[Path],
    search_dirs: list[Path],
    *,
    include_re: re.Pattern[bytes] = _INCLUDE_RE,
) -> dict[Path, bytes]:
    """Recursively hash local source and included headers reachable from entry_paths."""
    pending = list(entry_paths)
    inputs: dict[Path, bytes] = {}
    while pending:
        path = pending.pop().resolve()
        if path in inputs or not path.is_file():
            continue
        file_hash, incs = _scan_file(path, include_re)
        inputs[path] = file_hash
        for inc in incs:
            header = path.parent / inc
            if header.is_file():
                pending.append(header)
                continue
            for inc_dir in search_dirs:
                alt = inc_dir / inc
                if alt.is_file():
                    pending.append(alt)
                    break
    return inputs


def _probe_digest(src: Path) -> str:
    """Fast pure-Python local header graph digest (includes inactive #if 0 branches)."""
    compiler = probes.compiler_args(src)
    version = _compiler_identity(compiler[0])
    command = list(map(str, probes.compile_command(src, Path(probes.product(src)))))
    digest = hashlib.sha256(json.dumps([version, command]).encode())

    src_path = Path(src)
    if not src_path.is_absolute() and not src_path.is_file():
        candidate = NATIVE_REPO / src_path
        if candidate.is_file():
            src_path = candidate
    if not src_path.is_file():
        raise FileNotFoundError(src_path)
    extra_dirs = _include_dirs_from_args(compiler, NATIVE_REPO)
    inputs = collect_local_includes([src_path], extra_dirs, include_re=_INCLUDE_RE)
    for path in sorted(inputs):
        digest.update(os.fsencode(path) + b"\0" + inputs[path])
    return digest.hexdigest()


def default_probe_cache_dir() -> Path:
    override = os.environ.get("HACKTION_PROBE_CACHE")
    if override:
        return Path(override).expanduser().resolve()
    return _guard_output_path(ROOT / ".devtools/bench-bin", "probe cache", forbid_active_repos=True)


def default_module_cache_dir(fallback: Path | None = None) -> Path:
    override = os.environ.get("CLANG_MODULE_CACHE_PATH")
    if override:
        return Path(override)
    persistent = ROOT / ".devtools/cache/clang-modules"
    try:
        persistent.mkdir(parents=True, exist_ok=True)
        return persistent
    except OSError:
        if fallback is not None:
            fallback.mkdir(parents=True, exist_ok=True)
            return fallback
        return Path("/tmp/hacktion-clang-modules")


def _compile_env(cache_dir: Path) -> dict[str, str]:
    env = dict(os.environ)
    if not env.get("CLANG_MODULE_CACHE_PATH"):
        env["CLANG_MODULE_CACHE_PATH"] = str(default_module_cache_dir(cache_dir / ".clang-modules"))
    return env


def _cached_native_probe(src: Path, cache_dir: Path, *, runner=None) -> tuple[int, Path]:
    cache_dir.mkdir(parents=True, exist_ok=True)
    try:
        digest = _probe_digest(src)
    except (OSError, subprocess.CalledProcessError) as exc:
        print(f"cannot fingerprint {src}: {exc}", file=sys.stderr)
        return 1, cache_dir / probes.product(src)
    exe = cache_dir / f"{probes.product(src)}-{digest}"
    if exe.is_file() and os.access(exe, os.X_OK):
        return 0, exe
    tmp_out = cache_dir / f".{src.stem}-{digest}-{os.getpid()}-{threading.get_ident()}"
    cmd = probes.compile_command(src, tmp_out)
    if runner is not None:
        try:
            runner(*cmd)
            rc = 0
        except Exception:
            tmp_out.unlink(missing_ok=True)
            raise
    else:
        rc = subprocess.run(cmd, cwd=NATIVE_REPO, env=_compile_env(cache_dir)).returncode
    if rc != 0:
        tmp_out.unlink(missing_ok=True)
        return rc, exe
    os.replace(tmp_out, exe)
    return 0, exe


def cmd_bench(args: argparse.Namespace) -> int:
    rc = 0
    cache_dir = default_probe_cache_dir()
    if args.target in ("scheduler", "qos", "all"):
        rc |= subprocess.run(
            [sys.executable, "-B", "tools/perf-suite/scheduler_qos_bench.py", "--quick", "--json"],
            cwd=str(NATIVE_REPO),
        ).returncode
    if args.target in ("memory", "all"):
        for key in ("memory", "gpu"):
            c_rc, exe = _cached_native_probe(TOOLS / probes.source_path(key), cache_dir)
            cmd = [str(exe), "--quick", "--dram", "--json"] if key == "memory" else [str(exe), "--quick", "--json"]
            rc |= c_rc or subprocess.run(cmd, cwd=str(NATIVE_REPO)).returncode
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
