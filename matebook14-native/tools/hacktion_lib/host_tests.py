"""Host-test discovery, reverse dependency graph, cached parallel runner, and ASan support."""
from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
import contextlib
from dataclasses import dataclass
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import subprocess
import sys
import threading
import time
from typing import Any

# Support both package import (`from hacktion_lib import host_tests`) and direct script invocation.
if __package__ in (None, ""):
    _TOOLS = Path(__file__).resolve().parents[1]
    for _p in (str(_TOOLS), str(_TOOLS / "perf-suite")):
        if _p not in sys.path:
            sys.path.insert(0, _p)
    from hacktion_lib.paths import INTELXE_REPO, NATIVE_REPO, ROOT, _guard_output_path
    from hacktion_lib.probes import _compiler_identity, collect_local_includes, default_module_cache_dir
else:
    from .paths import INTELXE_REPO, NATIVE_REPO, ROOT, _guard_output_path
    from .probes import _compiler_identity, collect_local_includes, default_module_cache_dir

_ANY_INCLUDE_RE = re.compile(rb'^\s*#\s*(?:include|import)\s*[<"]([^>"\n]+)[>"]', re.M)
# Throttle concurrent 40k-line NVMTLDevice.m unity-TU compilations so 4-vCPU CI runners never thrash or time out.
_HEAVY_COMPILE_SEM = threading.Semaphore(max(1, min(4, (os.cpu_count() or 4) // 2)))

# Extra translation units required by specific host tests (relative to repo_root).
EXTRA_SOURCES: dict[str, tuple[str, ...]] = {
    "kernel/IntelXe/tests/lr_test.cpp": ("kernel/IntelXe/xe_uapi_args.cpp",),
    "kernel/IntelXe/tests/mem_query_test.cpp": ("kernel/IntelXe/xe_platform.cpp",),
    "kernel/IntelXe/tests/mtl_m1a_test.cpp": ("kernel/IntelXe/xe_platform.cpp",),
    "kernel/IntelXe/tests/mtl_m1b_test.cpp": ("kernel/IntelXe/xe_platform.cpp", "kernel/IntelXe/xe_uapi_args.cpp"),
    "kernel/IntelXe/tests/mtl_m4_test.cpp": ("kernel/IntelXe/xe_platform.cpp",),
    "kernel/IntelXe/tests/pcode_test.cpp": ("kernel/IntelXe/xe_platform.cpp",),
    "kernel/IntelXe/tests/platform_test.cpp": ("kernel/IntelXe/xe_platform.cpp",),
    "kernel/IntelXe/tests/dupimport.c": ("kernel/IntelXe/tests/support/dupimport_mtl.cpp",),
    "kernel/IntelXe/tests/pmt_test.cpp": ("kernel/IntelXe/xe_platform.cpp",),
    "kernel/IntelXe/tests/uapi_test.cpp": ("kernel/IntelXe/xe_uapi_args.cpp",),
    "kernel/IntelXeFB/tests/edidhpd_test.cpp": ("kernel/IntelXeFB/IntelXeEdid.cpp",),
    "kernel/IntelXeFB/tests/plan_test.cpp": ("kernel/IntelXeFB/IntelXeEdid.cpp",),
    "videotoolbox/tests/av1parse_test.c": ("videotoolbox/vtdirect_av1.c",),
    "videotoolbox/tests/h264parse_test.c": ("videotoolbox/vtdirect_h264.c",),
    "videotoolbox/tests/hevcparse_test.c": ("videotoolbox/vtdirect_hevc.c",),
    "videotoolbox/tests/vp9parse_test.c": ("videotoolbox/vtdirect_vp9.c",),
    "videotoolbox/tests/nal_length_test.c": ("videotoolbox/vtdirect_h264.c", "videotoolbox/vtdirect_hevc.c"),
    "videotoolbox/tests/color_meta_test.c": tuple(f"videotoolbox/vtdirect_{c}.c" for c in ("h264", "hevc", "av1")),
}

# Tests that require live GPU / WindowServer / display hardware to execute.
LIVE_TESTS: frozenset[str] = frozenset({
    "kernel/IntelXe/tests/dupimport.c",
    "kernel/IntelXeFB/tests/packed10_probe.cpp",
    "videotoolbox/tests/frame_delay_test.c",
})

# The streams and per-frame reference data ship together in videotoolbox/tests.
VIDEO_VECTORS = {f"{codec}parse_test": (codec, suffix) for codec, suffix in
                 (("av1", ".ivf"), ("vp9", ".ivf"), ("h264", ".264"), ("hevc", ".265"))}

# Mandatory offline tests enforced by `hacktion check --scope xe`.
REQUIRED_XE_TESTS: tuple[str, ...] = (
    "kernel/IntelXe/tests/mem_query_test.cpp",
    "kernel/IntelXeFB/tests/timing_check_test.cpp",
    "kernel/IntelXe/tests/mtl_tile4_dpt_test.cpp",
    "kernel/IntelXe/tests/bcs_gen125_test.cpp",
    "kernel/IntelXe/tests/slpcboost_test.cpp",
    "kernel/IntelXe/tests/dispboost_test.cpp",
    "nullmoth/kexts/NVRM/accel/tests/nmx_present_stats_test.cpp",
    "nullmoth/kexts/NVRM/accel/tests/nmx_la08_test.cpp",
    "kernel/IntelXeFB/tests/phase_test.cpp",
    "kernel/IntelXeFB/tests/frame_trace_test.cpp",
    "nullmoth/plugin/tests/scanout_tile4_test.m",
    "nullmoth/plugin/tests/spvpack_test.c",
    "videotoolbox/tests/cbr_filler_test.c",
)

ASAN_FLAGS: tuple[str, ...] = (
    "-fsanitize=address,undefined",
    "-fno-sanitize-recover=all",
    "-fno-omit-frame-pointer",
    "-g",
)


@dataclass(frozen=True)
class HostTestSpec:
    id: str
    name: str
    suite: str
    repo_root: Path
    source: str
    extra_sources: tuple[str, ...] = ()
    include_dirs: tuple[str, ...] = ()
    system_include_dirs: tuple[str, ...] = ()
    compiler: str = "c++"
    flags: tuple[str, ...] = ()
    frameworks: tuple[str, ...] = ()
    libs: tuple[str, ...] = ()
    category: str = "offline"  # "offline" | "live" | "build_only"
    required: bool = False

    def build_command(self, out_path: Path | str, *, asan: bool = False) -> list[str]:
        cmd: list[str] = [self.compiler, *self.flags]
        if asan:
            cmd.extend(ASAN_FLAGS)
        for inc in self.include_dirs:
            cmd.append(f"-I{inc}")
        for sinc in self.system_include_dirs:
            cmd.extend(("-isystem", sinc))
        cmd.append(self.source)
        cmd.extend(self.extra_sources)
        for fw in self.frameworks:
            cmd.extend(("-framework", fw))
        cmd.extend(self.libs)
        cmd.extend(("-o", str(out_path)))
        return cmd

    def source_path(self) -> Path:
        return self.repo_root / self.source


def default_test_cache_dir() -> Path:
    override = os.environ.get("HACKTION_TEST_CACHE")
    if override:
        return Path(override).expanduser().resolve()
    return _guard_output_path(ROOT / ".devtools/test-cache", "host test cache", forbid_active_repos=True)


def _spec_for_xe_file(rel: str, full_path: Path) -> HostTestSpec:
    stem = full_path.stem
    req = rel in REQUIRED_XE_TESTS
    extra = EXTRA_SOURCES.get(rel, ())

    if rel == "kernel/IntelXe/tests/dupimport.c":
        return HostTestSpec(
            id=f"IntelXe/{stem}", name=stem, suite="IntelXe", repo_root=INTELXE_REPO,
            source=rel, extra_sources=extra,
            include_dirs=("kernel/IntelXe/uapi", "kernel/IntelXe"),
            compiler="clang", flags=("-O2",),
            frameworks=("IOKit", "IOSurface", "CoreFoundation"),
            category="live", required=req,
        )
    if rel == "kernel/IntelXeFB/tests/packed10_probe.cpp":
        return HostTestSpec(
            id=f"IntelXeFB/{stem}", name=stem, suite="IntelXeFB", repo_root=INTELXE_REPO,
            source=rel, extra_sources=extra,
            include_dirs=("kernel/IntelXeFB",),
            compiler="c++", flags=("-std=c++17",),
            frameworks=("CoreGraphics",),
            category="live", required=req,
        )
    if rel.startswith("kernel/IntelXe/tests/"):
        flags = ("-std=c++17", "-Wall", "-Wextra", "-Werror", "-pthread") if req else (
            "-std=c++17", "-Wall", "-Wextra", "-pthread"
        )
        return HostTestSpec(
            id=f"IntelXe/{stem}", name=stem, suite="IntelXe", repo_root=INTELXE_REPO,
            source=rel, extra_sources=extra,
            include_dirs=("kernel/IntelXe", "kernel/IntelXeFB"),
            compiler="c++", flags=flags,
            category="live" if rel in LIVE_TESTS else "offline", required=req,
        )
    if rel.startswith("kernel/IntelXeFB/tests/"):
        flags = ("-std=c++17", "-Wall", "-Wextra", "-Werror", "-pthread") if req else (
            "-std=c++17", "-Wall", "-Wextra", "-pthread"
        )
        return HostTestSpec(
            id=f"IntelXeFB/{stem}", name=stem, suite="IntelXeFB", repo_root=INTELXE_REPO,
            source=rel, extra_sources=extra,
            include_dirs=("kernel/IntelXeFB",),
            compiler="c++", flags=flags,
            category="live" if rel in LIVE_TESTS else "offline", required=req,
        )
    if rel.startswith("nullmoth/kexts/NVRM/accel/tests/"):
        flags = ("-std=c++17", "-Wall", "-Wextra", "-Werror", "-pthread") if req else (
            "-std=c++17", "-Wall", "-Wextra", "-pthread"
        )
        return HostTestSpec(
            id=f"NVRM/{stem}", name=stem, suite="NVRM", repo_root=INTELXE_REPO,
            source=rel, extra_sources=extra,
            include_dirs=("nullmoth/kexts/NVRM/accel", "kernel/IntelXe/uapi"),
            compiler="c++", flags=flags,
            category="offline", required=req,
        )
    if rel.startswith("nullmoth/plugin/tests/"):
        if full_path.suffix == ".c":
            return HostTestSpec(
                id=f"NVMTLPlugin/{stem}", name=stem, suite="NVMTLPlugin", repo_root=INTELXE_REPO,
                source=rel, extra_sources=extra,
                include_dirs=("nullmoth/plugin", "nullmoth/plugin/tests", "external/Vulkan-Headers/include"),
                compiler="clang", flags=("-O2", "-Wall", "-Wextra"),
                libs=("-lm",), category="offline", required=req,
            )
        txt = full_path.read_text(errors="replace")
        if "NVMTLDevice.m" in txt:
            base_flags = ("-fobjc-arc", "-Wall", "-Wextra", "-Werror") if req else (
                "-fobjc-arc", "-Wall", "-Wextra"
            )
            flags = (*base_flags, "-D__builtin_ia32_pause()=(void)0") if platform.machine() != "x86_64" else base_flags
            return HostTestSpec(
                id=f"NVMTLPlugin/{stem}", name=stem, suite="NVMTLPlugin", repo_root=INTELXE_REPO,
                source=rel, extra_sources=extra,
                system_include_dirs=("nullmoth/plugin", "external/Vulkan-Headers/include"),
                compiler="clang", flags=flags,
                frameworks=("Foundation", "Metal", "IOSurface", "IOKit", "CoreFoundation"),
                category="offline", required=req,
            )
        return HostTestSpec(
            id=f"NVMTLPlugin/{stem}", name=stem, suite="NVMTLPlugin", repo_root=INTELXE_REPO,
            source=rel, extra_sources=extra,
            include_dirs=("nullmoth/plugin",),
            compiler="clang", flags=("-fobjc-arc", "-Wall", "-Wextra"),
            frameworks=("Foundation",),
            category="offline", required=req,
        )
    if rel.startswith("videotoolbox/tests/"):
        color_fw = ("CoreFoundation", "CoreMedia", "CoreVideo", "VideoToolbox")
        return HostTestSpec(
            id=f"VideoToolbox/{stem}", name=stem, suite="VideoToolbox", repo_root=INTELXE_REPO,
            source=rel, extra_sources=extra,
            include_dirs=("external/Vulkan-Headers/include", "videotoolbox"),
            compiler="clang", flags=("-O1", "-Wall"),
            frameworks=color_fw if stem in ("color_meta_test", "frame_delay_test") else (),
            category="live" if rel in LIVE_TESTS else "offline", required=req,
        )
    raise ValueError(f"Unsupported test path: {rel}")


def discover_host_tests(
    *,
    xe_repo: Path = INTELXE_REPO,
    native_repo: Path = NATIVE_REPO,
) -> list[HostTestSpec]:
    """Discover all host tests across intelxe-mtl and matebook14-native/drivers/FLMHPlatform."""
    specs: list[HostTestSpec] = []
    xe_scan_dirs = (
        xe_repo / "kernel/IntelXe/tests",
        xe_repo / "kernel/IntelXeFB/tests",
        xe_repo / "nullmoth/kexts/NVRM/accel/tests",
        xe_repo / "nullmoth/plugin/tests",
    )
    for d in xe_scan_dirs:
        if not d.is_dir():
            continue
        for p in sorted(d.iterdir()):
            if p.is_file() and p.suffix in (".cpp", ".c", ".m", ".mm"):
                rel = p.relative_to(xe_repo).as_posix()
                specs.append(_spec_for_xe_file(rel, p))

    vt_dir = xe_repo / "videotoolbox/tests"
    if vt_dir.is_dir():
        for p in sorted(vt_dir.glob("*_test.c")):
            rel = p.relative_to(xe_repo).as_posix()
            specs.append(_spec_for_xe_file(rel, p))

    flmh_dir = native_repo / "drivers/FLMHPlatform/tests"
    if flmh_dir.is_dir():
        for p in sorted(flmh_dir.glob("*.cpp")):
            rel = p.relative_to(native_repo).as_posix()
            specs.append(
                HostTestSpec(
                    id=f"FLMHPlatform/{p.stem}",
                    name=p.stem,
                    suite="FLMHPlatform",
                    repo_root=native_repo,
                    source=rel,
                    include_dirs=("drivers/FLMHPlatform",),
                    compiler="clang++",
                    flags=("-std=c++17", "-Wall", "-Werror"),
                    category="offline",
                    required=True,
                )
            )
    return specs


def resolve_test_dependencies(spec: HostTestSpec) -> dict[Path, bytes]:
    """Recursively collect all local repo files included by a HostTestSpec and their SHA-256 digests."""
    search_dirs = [
        spec.repo_root / d for d in (*spec.include_dirs, *spec.system_include_dirs)
    ]
    entries = [spec.repo_root / spec.source] + [spec.repo_root / s for s in spec.extra_sources]
    return collect_local_includes(entries, search_dirs, include_re=_ANY_INCLUDE_RE)


def test_digest(spec: HostTestSpec, *, asan: bool = False) -> str:
    compiler_id = _compiler_identity(spec.compiler)
    cmd = spec.build_command(spec.name, asan=asan)
    h = hashlib.sha256(json.dumps([compiler_id, cmd, asan]).encode("utf-8"))
    deps = resolve_test_dependencies(spec)
    for path in sorted(deps):
        h.update(os.fsencode(path) + b"\0" + deps[path])
    return h.hexdigest()


def build_reverse_dep_graph(
    specs: list[HostTestSpec],
    *,
    root: Path = ROOT,
) -> dict[str, set[str]]:
    """Map repo-relative file path -> set of HostTestSpec.id affected by changes to that file."""
    rev: dict[str, set[str]] = {}
    root_res = root.resolve()
    for spec in specs:
        deps = resolve_test_dependencies(spec)
        for dep in deps:
            try:
                rel = dep.resolve().relative_to(root_res).as_posix()
            except ValueError:
                rel = dep.as_posix()
            rev.setdefault(rel, set()).add(spec.id)
            # If a header foo.h / foo.hpp is included, also map its sibling foo.cpp / foo.c.
            if dep.suffix in (".h", ".hpp", ".inc"):
                for ext in (".cpp", ".c", ".m"):
                    sib = dep.with_suffix(ext)
                    if sib.is_file():
                        try:
                            srel = sib.resolve().relative_to(root_res).as_posix()
                        except ValueError:
                            srel = sib.as_posix()
                        rev.setdefault(srel, set()).add(spec.id)
    return rev


def select_affected_python_tests(
    changed_paths: list[str],
    *,
    native_repo: Path = NATIVE_REPO,
    root: Path = ROOT,
) -> list[Path]:
    """Find matebook14-native/tests/test_*.py modules affected by changed repo-relative paths."""
    tests_dir = native_repo / "tests"
    if not tests_dir.is_dir():
        return []
    all_tests = sorted(tests_dir.glob("test_*.py"))
    selected: set[Path] = set()
    root_res = root.resolve()

    # Pre-read test contents for lightweight module-name matching.
    test_texts = {p: p.read_text(errors="replace") for p in all_tests}
    test_rels = {p: p.resolve().relative_to(root_res).as_posix() for p in all_tests}

    for rel in changed_paths:
        norm = rel.replace("\\", "/").lstrip("./")
        for p, trel in test_rels.items():
            if norm == trel:
                selected.add(p)
        if not norm.startswith("matebook14-native/") and norm not in ("hacktion", "fastbuild"):
            continue
        if norm in ("hacktion", "fastbuild") or norm.startswith("matebook14-native/tools/hacktion_lib/"):
            for name in ("test_hacktion_cli.py", "test_probe_build.py", "test_host_tests.py"):
                cand = tests_dir / name
                if cand.is_file():
                    selected.add(cand)
        stem = Path(norm).stem
        if stem and stem not in ("__init__", "README"):
            token_re = re.compile(rf"\b{re.escape(stem)}\b")
            for p, txt in test_texts.items():
                if token_re.search(txt):
                    selected.add(p)
        if norm.startswith("matebook14-native/board/"):
            for name in ("test_suite.py", "test_sleep_lab.py", "test_asset_hygiene.py"):
                cand = tests_dir / name
                if cand.is_file():
                    selected.add(cand)
        if norm.startswith("matebook14-native/drivers/integrations/battery/"):
            for name in ("test_battery_patch.py", "test_probe_build.py"):
                cand = tests_dir / name
                if cand.is_file():
                    selected.add(cand)
    return sorted(selected)


def git_changed_files(root: Path = ROOT) -> tuple[list[str], str]:
    """Return (changed repo-relative paths, source description)."""
    try:
        cp = subprocess.run(
            ["git", "--no-optional-locks", "status", "--porcelain", "-uall"],
            cwd=str(root), capture_output=True, text=True, errors="replace", timeout=10,
        )
        if cp.returncode == 0:
            changed: list[str] = []
            for line in cp.stdout.splitlines():
                if len(line) < 4:
                    continue
                path_part = line[3:].strip()
                if " -> " in path_part:
                    path_part = path_part.split(" -> ", 1)[1].strip()
                path_part = path_part.strip('"')
                if path_part:
                    changed.append(path_part)
            if changed:
                return sorted(set(changed)), "working-tree"
        cp2 = subprocess.run(
            ["git", "--no-optional-locks", "diff", "--name-only", "HEAD~1..HEAD"],
            cwd=str(root), capture_output=True, text=True, errors="replace", timeout=10,
        )
        if cp2.returncode == 0:
            prev = [ln.strip() for ln in cp2.stdout.splitlines() if ln.strip()]
            if prev:
                return sorted(set(prev)), "HEAD~1..HEAD"
    except (OSError, subprocess.SubprocessError):
        pass
    return [], "fallback-smoke"


def select_affected_host_tests(
    specs: list[HostTestSpec],
    changed_paths: list[str],
    *,
    root: Path = ROOT,
    fallback_required: bool = True,
) -> list[HostTestSpec]:
    if not changed_paths:
        return [s for s in specs if s.required] if fallback_required else []
    rev = build_reverse_dep_graph(specs, root=root)
    spec_by_id = {s.id: s for s in specs}
    selected_ids: set[str] = set()
    for rel in changed_paths:
        norm = rel.replace("\\", "/").lstrip("./")
        for name, (codec, _) in VIDEO_VECTORS.items():
            if norm.startswith(f"intelxe-mtl/videotoolbox/tests/{codec}/"):
                selected_ids.add(f"VideoToolbox/{name}")
        if norm.startswith("intelxe-mtl/videotoolbox/encoder/"):
            selected_ids.update(s.id for s in specs if s.suite == "VideoToolbox")
        if norm in rev:
            selected_ids.update(rev[norm])
        elif fallback_required:
            # Apply suite smoke fallback per unmatched path so cross-module edits never drop unmatched suites.
            if norm.startswith("intelxe-mtl/kernel/IntelXe/"):
                selected_ids.update(s.id for s in specs if s.suite == "IntelXe" and s.required)
            elif norm.startswith("intelxe-mtl/kernel/IntelXeFB/"):
                selected_ids.update(s.id for s in specs if s.suite == "IntelXeFB" and s.required)
            elif norm.startswith("intelxe-mtl/nullmoth/kexts/NVRM/"):
                selected_ids.update(s.id for s in specs if s.suite == "NVRM" and s.required)
            elif norm.startswith("intelxe-mtl/nullmoth/plugin/"):
                selected_ids.update(s.id for s in specs if s.suite == "NVMTLPlugin" and s.required)
            elif norm.startswith("matebook14-native/drivers/FLMHPlatform/"):
                selected_ids.update(s.id for s in specs if s.suite == "FLMHPlatform")
    return [spec_by_id[i] for i in sorted(selected_ids) if i in spec_by_id]


def _is_heavy_unity_spec(spec: HostTestSpec) -> bool:
    return spec.suite == "NVMTLPlugin" and "nullmoth/plugin" in spec.system_include_dirs


def _compile_host_test_cached(
    spec: HostTestSpec,
    cache_dir: Path,
    *,
    asan: bool = False,
    timeout: int = 30,
) -> tuple[Path | None, bool, float, str, dict[str, Any] | None]:
    """Phase 1: compile HostTestSpec into content-addressed cache if needed."""
    src_full = spec.source_path()
    if not src_full.is_file():
        return None, False, 0.0, "", {
            "id": spec.id, "suite": spec.suite, "category": spec.category,
            "status": "fail", "rc": 1, "cache_hit": False,
            "build_ms": 0.0, "run_ms": 0.0, "output": f"missing source: {src_full}",
        }

    cache_dir.mkdir(parents=True, exist_ok=True)
    digest = test_digest(spec, asan=asan)
    tag = f"{spec.suite}-{spec.name}{'-asan' if asan else ''}-{digest[:20]}"
    exe = cache_dir / tag

    build_ms = 0.0
    cache_hit = exe.is_file() and os.access(exe, os.X_OK)
    build_out = ""
    if not cache_hit:
        tmp_exe = cache_dir / f".{tag}.{os.getpid()}.{threading.get_ident()}"
        cmd = spec.build_command(tmp_exe, asan=asan)
        env = dict(os.environ)
        if not env.get("CLANG_MODULE_CACHE_PATH"):
            env["CLANG_MODULE_CACHE_PATH"] = str(default_module_cache_dir(cache_dir / ".clang-modules"))
        build_timeout = max(timeout, 300)
        gate = _HEAVY_COMPILE_SEM if _is_heavy_unity_spec(spec) else contextlib.nullcontext()
        with gate:
            t0 = time.monotonic()
            try:
                cp = subprocess.run(
                    cmd, cwd=str(spec.repo_root), env=env,
                    capture_output=True, text=True, errors="replace", timeout=build_timeout,
                )
            except subprocess.TimeoutExpired:
                build_ms = round((time.monotonic() - t0) * 1000, 2)
                tmp_exe.unlink(missing_ok=True)
                return None, False, build_ms, "", {
                    "id": spec.id, "suite": spec.suite, "category": spec.category,
                    "status": "build_timeout", "rc": 124, "cache_hit": False,
                    "build_ms": build_ms, "run_ms": 0.0,
                    "output": f"compile timeout after {build_timeout}s",
                }
            build_ms = round((time.monotonic() - t0) * 1000, 2)
        build_out = ((cp.stdout or "") + ("\n" + cp.stderr if cp.stderr else "")).strip()
        if cp.returncode != 0:
            tmp_exe.unlink(missing_ok=True)
            return None, False, build_ms, build_out, {
                "id": spec.id, "suite": spec.suite, "category": spec.category,
                "status": "build_fail", "rc": cp.returncode, "cache_hit": False,
                "build_ms": build_ms, "run_ms": 0.0, "output": build_out,
            }
        os.replace(tmp_exe, exe)
    return exe, cache_hit, build_ms, build_out, None


def _test_cases(spec: HostTestSpec) -> list[tuple[str, ...]]:
    if spec.suite != "VideoToolbox" or spec.name not in VIDEO_VECTORS:
        return [()]
    codec, suffix = VIDEO_VECTORS[spec.name]
    directory = spec.source_path().parent / codec
    streams = {p.stem for p in directory.glob("*" + suffix) if p.is_file()}
    golden = {p.stem for p in directory.glob("*.txt") if p.is_file()}
    if not streams or streams != golden:
        raise ValueError(f"{codec}: missing streams or reference data {sorted(streams ^ golden)}")
    return [(str(directory / (stem + suffix)), str(directory / (stem + ".txt"))) for stem in sorted(streams)]


def _finalize_or_exec_host_test(
    spec: HostTestSpec,
    exe: Path,
    cache_hit: bool,
    build_ms: float,
    build_out: str,
    *,
    asan: bool = False,
    include_live: bool = False,
    build_only: bool = False,
    timeout: int = 30,
) -> dict[str, Any]:
    """Phase 2: execute a compiled HostTestSpec binary (or mark built_only)."""
    if build_only or spec.category == "build_only" or (spec.category == "live" and not include_live):
        return {
            "id": spec.id, "suite": spec.suite, "category": spec.category,
            "status": "built_only", "rc": 0, "cache_hit": cache_hit,
            "build_ms": build_ms, "run_ms": 0.0,
            "output": f"compiled ({spec.category})",
        }

    run_timeout = max(timeout, 90) if asan else timeout
    t1 = time.monotonic()
    outputs = [build_out]
    completed = 0
    try:
        cases = _test_cases(spec)
        for case in cases:
            cp2 = subprocess.run(
                [str(exe), *case], cwd=str(spec.repo_root),
                capture_output=True, text=True, errors="replace",
                timeout=max(0.001, run_timeout - (time.monotonic() - t1)),
            )
            outputs.extend([Path(case[0]).name if case else "", cp2.stdout, cp2.stderr])
            if cp2.returncode:
                break
            completed += 1
        run_ms = round((time.monotonic() - t1) * 1000, 2)
        combined = "\n".join(x.strip() for x in outputs if x and x.strip())
        return {
            "id": spec.id, "suite": spec.suite, "category": spec.category,
            "status": "pass" if cp2.returncode == 0 else "fail",
            "cases_passed": completed, "cases_total": len(cases),
            "rc": cp2.returncode, "cache_hit": cache_hit,
            "build_ms": build_ms, "run_ms": run_ms, "output": combined,
        }
    except (ValueError, OSError) as exc:
        return dict(id=spec.id, suite=spec.suite, category=spec.category, status="fail", rc=1,
                    cache_hit=cache_hit, build_ms=build_ms, run_ms=round((time.monotonic() - t1) * 1000, 2),
                    output=str(exc))
    except subprocess.TimeoutExpired:
        run_ms = round((time.monotonic() - t1) * 1000, 2)
        return {
            "id": spec.id, "suite": spec.suite, "category": spec.category,
            "status": "timeout", "rc": 124, "cache_hit": cache_hit,
            "build_ms": build_ms, "run_ms": run_ms, "output": f"timeout after {run_timeout}s",
        }


def run_host_test_cached(
    spec: HostTestSpec,
    cache_dir: Path,
    *,
    asan: bool = False,
    include_live: bool = False,
    build_only: bool = False,
    timeout: int = 30,
) -> dict[str, Any]:
    """Compile (with content-addressed cache) and run a single HostTestSpec."""
    exe, cache_hit, build_ms, build_out, err = _compile_host_test_cached(
        spec, cache_dir, asan=asan, timeout=timeout
    )
    if err is not None or exe is None:
        return err or {
            "id": spec.id, "suite": spec.suite, "category": spec.category,
            "status": "build_fail", "rc": 1, "cache_hit": False,
            "build_ms": build_ms, "run_ms": 0.0, "output": build_out,
        }
    return _finalize_or_exec_host_test(
        spec, exe, cache_hit, build_ms, build_out,
        asan=asan, include_live=include_live, build_only=build_only, timeout=timeout,
    )


def run_host_tests_parallel(
    specs: list[HostTestSpec],
    cache_dir: Path,
    *,
    asan: bool = False,
    include_live: bool = False,
    build_only: bool = False,
    max_workers: int | None = None,
) -> list[dict[str, Any]]:
    if not specs:
        return []
    workers = max_workers or max(1, min(len(specs), os.cpu_count() or 8))
    # Phase 1: compile all uncached test binaries first (heavy unity-TUs scheduled first) so test
    # execution in Phase 2 never competes with clang for CPU cores on 4-vCPU CI runners.
    indexed = sorted(
        enumerate(specs),
        key=lambda pair: (0 if _is_heavy_unity_spec(pair[1]) else 1, pair[0]),
    )
    compiled: list[tuple[Path | None, bool, float, str, dict[str, Any] | None] | None] = [None] * len(specs)
    with ThreadPoolExecutor(max_workers=workers) as pool:
        build_futs = [
            (orig_idx, pool.submit(_compile_host_test_cached, spec, cache_dir, asan=asan))
            for orig_idx, spec in indexed
        ]
        for orig_idx, fut in build_futs:
            compiled[orig_idx] = fut.result()

    # Phase 2: execute compiled test binaries without compiler CPU contention, preserving original order.
    ordered_results: list[dict[str, Any] | None] = [None] * len(specs)
    with ThreadPoolExecutor(max_workers=workers) as pool:
        run_futs = []
        for orig_idx, spec in enumerate(specs):
            entry = compiled[orig_idx]
            assert entry is not None
            exe, cache_hit, build_ms, build_out, err = entry
            if err is not None or exe is None:
                ordered_results[orig_idx] = err
            else:
                run_futs.append(
                    (
                        orig_idx,
                        pool.submit(
                            _finalize_or_exec_host_test,
                            spec,
                            exe,
                            cache_hit,
                            build_ms,
                            build_out,
                            asan=asan,
                            include_live=include_live,
                            build_only=build_only,
                        ),
                    )
                )
        for orig_idx, fut in run_futs:
            ordered_results[orig_idx] = fut.result()
    return [r for r in ordered_results if r is not None]


def _run_python_tests_parallel(test_paths: list[Path], native_repo: Path = NATIVE_REPO) -> list[dict[str, Any]]:
    if not test_paths:
        return []

    def _one(path: Path) -> dict[str, Any]:
        t0 = time.monotonic()
        cp = subprocess.run(
            [sys.executable, "-B", "-m", "unittest", "discover", "-s", "tests", "-p", path.name, "-v"],
            cwd=str(native_repo), capture_output=True, text=True, errors="replace",
        )
        dt = round((time.monotonic() - t0) * 1000, 2)
        out = ((cp.stdout or "") + ("\n" + cp.stderr if cp.stderr else "")).strip()
        return {
            "id": f"python/{path.stem}", "suite": "PythonUnit", "category": "offline",
            "status": "pass" if cp.returncode == 0 else "fail",
            "rc": cp.returncode, "cache_hit": False, "build_ms": 0.0, "run_ms": dt,
            "output": out,
        }

    workers = max(1, min(len(test_paths), os.cpu_count() or 6))
    with ThreadPoolExecutor(max_workers=workers) as pool:
        return list(pool.map(_one, test_paths))


def cmd_test(args: argparse.Namespace) -> int:
    t_start = time.monotonic()
    specs = discover_host_tests()
    filt = getattr(args, "filter", None)
    if filt:
        specs = [s for s in specs if filt.lower() in s.id.lower() or filt.lower() in s.source.lower()]

    if getattr(args, "list", False):
        rows = [
            {
                "id": s.id, "suite": s.suite, "category": s.category,
                "required": s.required, "source": s.source,
                "extra_sources": list(s.extra_sources),
            }
            for s in specs
        ]
        if getattr(args, "json", False):
            print(json.dumps({"total": len(rows), "tests": rows}, indent=2))
        else:
            by_cat: dict[str, int] = {}
            for r in rows:
                by_cat[r["category"]] = by_cat.get(r["category"], 0) + 1
            print(f"Discovered {len(rows)} host tests ({by_cat}):")
            for r in rows:
                req_tag = " [required]" if r["required"] else ""
                print(f"  {r['id']:<44} {r['category']:<10} {r['source']}{req_tag}")
        return 0

    run_all = bool(getattr(args, "all", False))
    asan = bool(getattr(args, "asan", False))
    include_live = bool(getattr(args, "include_live", False))
    build_only = bool(getattr(args, "build_only", False))
    as_json = bool(getattr(args, "json", False))

    changed_paths: list[str] = []
    change_source = "all"
    py_tests: list[Path] = []
    if run_all or (filt and not getattr(args, "changed", False)):
        if filt and not run_all:
            change_source = "filter"
        selected = specs if (include_live or build_only) else [s for s in specs if s.category in ("offline", "build_only")]
    else:
        changed_paths, change_source = git_changed_files(ROOT)
        selected = select_affected_host_tests(specs, changed_paths, root=ROOT, fallback_required=True)
        if not filt and not build_only:
            py_tests = select_affected_python_tests(changed_paths, native_repo=NATIVE_REPO, root=ROOT)
        if not filt and not selected and not py_tests:
            selected = [s for s in specs if s.required]
            change_source = "fallback-smoke"

    if not selected and not py_tests:
        message = "no runnable tests selected (check --filter, --changed or --include-live)"
        if as_json:
            print(json.dumps(dict(status="empty", selected=0, passed=0, failed=0, built_only=0,
                                  results=[], error=message)))
        else:
            print(f"ERROR: {message}", file=sys.stderr)
        return 2
    cache_dir = default_test_cache_dir()
    host_results = run_host_tests_parallel(
        selected, cache_dir, asan=asan, include_live=include_live, build_only=build_only
    )
    py_results = _run_python_tests_parallel(py_tests) if py_tests else []
    results = host_results + py_results
    total_ms = round((time.monotonic() - t_start) * 1000, 2)

    failures = [r for r in results if r["status"] not in ("pass", "built_only")]
    summary = {
        "mode": "all" if run_all else "filter" if change_source == "filter" else "changed",
        "change_source": change_source,
        "changed_files": changed_paths,
        "asan": asan,
        "discovered_total": len(specs),
        "selected": len(results),
        "passed": sum(1 for r in results if r["status"] == "pass"),
        "built_only": sum(1 for r in results if r["status"] == "built_only"),
        "failed": len(failures),
        "cache_hits": sum(1 for r in host_results if r["cache_hit"]),
        "total_ms": total_ms,
        "results": results,
    }
    if as_json:
        print(json.dumps(summary, indent=2, ensure_ascii=False))
    else:
        for r in results:
            tag = "CACHE" if r["cache_hit"] else "BUILD"
            if r["status"] in ("pass", "built_only"):
                action = "BUILT" if r["status"] == "built_only" else "PASS"
                cases = f"{r['cases_passed']}/{r['cases_total']} cases, " if r.get("cases_total", 0) > 1 else ""
                print(
                    f"{action}: [{r['id']}] ({cases}{r['status']}, {tag}, "
                    f"build={r['build_ms']:.0f}ms run={r['run_ms']:.0f}ms)"
                )
            else:
                print(f"FAIL: [{r['id']}] ({r['status']}, rc={r['rc']})", file=sys.stderr)
                if r["output"]:
                    print(r["output"], file=sys.stderr)
        print(
            f"\n{'FAIL' if failures else 'PASS' if summary['passed'] else 'BUILT'}: {summary['passed']} passed, "
            f"{summary['built_only']} built-only, {summary['failed']} failed "
            f"(selected={summary['selected']}/{summary['discovered_total']}, "
            f"cache_hits={summary['cache_hits']}, total={total_ms:.0f}ms, mode={summary['mode']})"
        )
    return 1 if failures else 0


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(description="Incremental cached host-test runner for matebook-hackintosh")
    mode = p.add_mutually_exclusive_group()
    mode.add_argument("--changed", action="store_true", help="Run only tests affected by git changes (default)")
    mode.add_argument("--all", action="store_true", help="Run all offline host tests")
    mode.add_argument("--list", action="store_true", help="List all discovered host tests")
    p.add_argument("--asan", action="store_true", help="Compile & run with AddressSanitizer + UBSan")
    p.add_argument("--include-live", action="store_true", help="Also execute live hardware tests")
    p.add_argument("--build-only", action="store_true", help="Compile tests without executing")
    p.add_argument("--filter", help="Substring filter for test id/source")
    p.add_argument("--json", action="store_true", help="Emit JSON output")
    return p


if __name__ == "__main__":
    raise SystemExit(cmd_test(build_parser().parse_args()))
