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
import tempfile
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

    version = subprocess.check_output([compiler_bin, "--version"], text=True, cwd=NATIVE_REPO,
                                      stderr=subprocess.STDOUT)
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


def _bench_drag(command) -> int:
    # Keep raw intervals and snapshots replayable. A zero process exit alone
    # only means AppKit managed to collect its callbacks.
    if str(TOOLS / "frame-pacing") not in sys.path:
        sys.path.insert(0, str(TOOLS / "frame-pacing"))
    from report import report
    p = subprocess.run(command, cwd=str(NATIVE_REPO), text=True, stdout=subprocess.PIPE)
    try:
        if p.returncode:
            raise ValueError(f"drag probe exited {p.returncode}")
        data = json.loads(p.stdout)
        result = report(data)
    except (ValueError, KeyError, TypeError) as exc:
        print(json.dumps(dict(status="unverified", reason=str(exc))), flush=True)
        return 2
    incomplete = ("gap" in result or not result["visible_120hz"] or result["clock"] != "CADisplayLink"
                  or result["synthetic"] is not False)
    ok = result["engineering"] and result["issue_signoff"]["issue1"]["pass"]
    status = "unverified" if incomplete else "observed" if ok else "failed"
    print(json.dumps(dict(data, status=status, analysis=result, signoff=False), allow_nan=False), flush=True)
    return 2 if incomplete else int(not ok)


def _bench_audio(command, seconds) -> int:
    p = subprocess.run(command, cwd=str(NATIVE_REPO), text=True, stdout=subprocess.PIPE)
    try:
        row = json.loads(p.stdout)
    except (TypeError, ValueError):
        row = None
    if not isinstance(row, dict) or p.returncode or not probes.complete_audio(row, seconds):
        print(json.dumps(dict(status="unverified", result=row, exit=p.returncode)), flush=True)
        return 2
    failed = bool(row["late"] or row["overloads"])
    print(json.dumps(dict(row, status="failed" if failed else "observed")), flush=True)
    return int(failed)


def _bench_msaa(library: Path) -> int:
    """Demand real RCS work after a media-only open. A normal graphics device is the control."""
    library = library.resolve()
    source = TOOLS / probes.source_path("msaa")
    checks = []
    try:
        if library.name != "libvulkan_intel.dylib" or not library.is_file():
            raise ValueError("expected a local libvulkan_intel.dylib")
        subprocess.run(["codesign", "--verify", "--strict", library], check=True, timeout=10)
        digest = hashlib.sha256(library.read_bytes()).hexdigest()
        with tempfile.TemporaryDirectory(prefix="mtl-companion-") as tmp:
            rc, exe = _cached_native_probe(source, default_probe_cache_dir())
            if rc:
                return 2
            shader = Path(tmp) / "check.spv"
            subprocess.run(["glslangValidator", "-V", "--target-env", "vulkan1.1",
                            "-o", shader, source.with_suffix(".comp")], check=True, timeout=30, stdout=sys.stderr)
            for graphics in (False, True):
                env = {k: v for k, v in os.environ.items() if not k.startswith(("DYLD_", "INTEL_DEBUG", "ANV_"))}
                env.update(INTEL_DEBUG="submit", DYLD_PRINT_LIBRARIES="1")
                p = subprocess.run([exe, library, shader, *(["control"] if graphics else [])],
                                   stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=env, timeout=35)
                if p.returncode or "PASS 8 rounds 81920 samples" not in p.stdout:
                    print(json.dumps(dict(status="failed", graphics=graphics, exit=p.returncode,
                                          reason=p.stdout.splitlines()[-1:])))
                    return 1
                images = [l for l in p.stdout.splitlines() if l.startswith("dyld[") and l.endswith("/" + library.name)]
                before, marker, _ = p.stdout.partition("family compute=")
                if (len(images) != 1 or not images[0].endswith(" " + str(library)) or not marker
                        or hashlib.sha256(library.read_bytes()).hexdigest() != digest):
                    raise ValueError("ICD identity or queue marker not confirmed")
                checks.append(dict(graphics=graphics, matched_samples=81920,
                                   initial_submits=before.count("Batch offset="),
                                   total_submits=p.stdout.count("Batch offset=")))
        # One compute, one video and one transfer queue in the first client.
        # The graphics control keeps its render init and both companions.
        observed = [r["initial_submits"] for r in checks] == [3, 6]
        print(json.dumps(dict(status="observed" if observed else "unverified",
                              sha256=digest, cases=checks, deferred_init=observed)))
        return 0 if observed else 2
    except (ValueError, OSError, subprocess.SubprocessError) as exc:
        print(json.dumps(dict(status="unverified", reason=str(exc), cases=checks)))
        return 2


def cmd_bench(args: argparse.Namespace) -> int:
    seconds = getattr(args, "seconds", None)
    pair, rate = getattr(args, "interfaces", None), getattr(args, "mbps", None)
    if getattr(args, "icd", None) is not None and args.target != "msaa":
        print("--icd is for bench msaa only", file=sys.stderr)
        return 2
    if args.target == "lan":
        if (not pair or pair[0] == pair[1] or not all(re.fullmatch(r"en[0-9]+", x) for x in pair)
                or rate is not None and not 1 <= rate <= 120
                or seconds is not None and (args.quick or not 1 <= seconds <= 60)):
            print("Use bench lan --interfaces en0 en1 [--mbps 1–120] [--seconds 1–60 | --quick]", file=sys.stderr)
            return 2
        rc, exe = _cached_native_probe(TOOLS / probes.source_path("lan"), default_probe_cache_dir())
        if rc:
            return 2
        duration = 2 if args.quick else seconds or 30
        results = []
        for src, dst in (pair, pair[::-1]):
            results.append(subprocess.run([str(exe), src, dst, str(rate or 60), str(duration)],
                                          cwd=str(NATIVE_REPO)).returncode)
        return 1 if 1 in results else 2 if any(results) else 0
    if pair is not None or rate is not None:
        print("--interfaces and --mbps are for bench lan only", file=sys.stderr)
        return 2
    if args.target == "msaa":
        if seconds is not None or args.quick:
            return 2
        return _bench_msaa(args.icd or Path("/Library/GPUBundles/nvmtl/libvulkan_intel.dylib"))
    if seconds is not None and (args.target != "audio" or not 1 <= seconds <= 600 or getattr(args, "quick", False)):
        print("--seconds requires bench audio, 1–600 seconds and no --quick", file=sys.stderr)
        return 2
    if args.target in ("display", "startup", "webkit") and not args.gui:
        print(f"{args.target} requires --gui for a visible window", file=sys.stderr)
        return 2
    rc = 0
    short = ["--quick"] if getattr(args, "quick", False) else []
    cache_dir = default_probe_cache_dir()
    if args.target in ("scheduler", "qos", "all"):
        rc |= subprocess.run(
            [sys.executable, "-B", "tools/perf-suite/scheduler_qos_bench.py", *short, "--json"],
            cwd=str(NATIVE_REPO),
        ).returncode
    if args.target in ("export", "all"):
        from system_cts_probe import collect, export_movies
        export = collect(lambda: export_movies(quick=bool(short)))
        print(json.dumps({"avfoundation_export": export}), flush=True)
        rc |= int(export["evidence_mode"] != "observed_auto")
    targets = {"memory": ("memory", "gpu"), "pixel": ("pixel",), "image": ("image",),
               "surface": ("surface",), "audio": ("audio",)}
    if args.gui:
        targets.update(display=("drag",), startup=("startup",), webkit=("webkit",))
    elif args.target == "all":
        print("SKIP: display, startup and WebKit require --gui", file=sys.stderr)
    for target, keys in targets.items():
        if args.target not in (target, "all"):
            continue
        for key in keys:
            c_rc, exe = _cached_native_probe(TOOLS / probes.source_path(key), cache_dir)
            flags = [*short, "--dram", "--json"] if key == "memory" else [*short, "--json"]
            if key == "startup":
                flags = ["--startup"]
            elif key == "surface":
                flags = ["--json"]
            elif key == "audio" and seconds is not None:
                flags = ["--seconds", str(seconds), "--json"]
            if c_rc:
                rc |= 1
            elif key == "drag":
                rc |= _bench_drag([str(exe), *flags])
            elif key == "audio":
                rc |= _bench_audio([str(exe), *flags], seconds or (2 if short else 10))
            else:
                rc |= subprocess.run([str(exe), *flags], cwd=str(NATIVE_REPO)).returncode
    # A surface can preserve all pixels via a copy while still lacking shared backing.
    if args.target in ("surface", "webkit", "display", "startup", "audio") and rc == 2:
        return 2
    return 1 if rc else 0
