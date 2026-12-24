"""Offline validation. No GUI, deployment, network or firmware inputs."""

import argparse
from concurrent.futures import ThreadPoolExecutor
import json
import os
import plistlib
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
os.chdir(ROOT)
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(ROOT / "tools/perf-suite"))
import probe_manifest as probes
from hacktion_lib.probes import (
    _cached_native_probe,
    default_module_cache_dir,
    default_probe_cache_dir,
)

board = Path("board/flmh-2024")
oc = board / "opencore"
sys.path.insert(0, str(oc.resolve()))
from gen_efi_config import compose


def run(*args, **kwargs):
    return subprocess.run(args, check=True, **kwargs)


def compile_tool(src, cache_dir):
    rc, exe = _cached_native_probe(src, cache_dir)
    if rc != 0:
        raise subprocess.CalledProcessError(rc, probes.compile_command(src, exe))
    print("compiled", probes.product(src))
    return exe


def check_docs():
    for doc in ROOT.rglob("*.md"):
        for link in re.findall(r"\]\(([^)]+)\)", doc.read_text()):
            if "://" not in link and not (doc.parent / link.split("#")[0]).exists():
                raise ValueError((doc, link))
    plists = []
    patches = []
    for path in ROOT.rglob("*"):
        if ".git" in path.parts or path.name == ".DS_Store" or not path.is_file():
            continue
        raw = path.read_bytes()
        if (
            path.suffix.lower() in {".aml", ".ucode", ".efi", ".bin", ".o", ".zip"}
            or b"\0" in raw
        ):
            raise ValueError(path)
        if path.suffix == ".py":
            compile(raw, str(path), "exec")
        if path.suffix == ".json":
            json.loads(raw)
        if path.suffix == ".plist":
            plists.append(path)
        if path.suffix == ".patch":
            patches.append(path)
    if plists:
        run("plutil", "-lint", *plists)
    for patch_path in patches:
        run("git", "apply", "--stat", patch_path, stdout=subprocess.DEVNULL)
    print("source and links OK")


def run_unittest_parallel():
    test_files = sorted((ROOT / "tests").glob("test_*.py"))
    if not test_files:
        raise ValueError("no test_*.py files found under tests/")

    def _run_module(path: Path):
        try:
            cp = subprocess.run(
                [sys.executable, "-B", "-m", "unittest", "discover", "-s", "tests", "-p", path.name, "-v"],
                cwd=str(ROOT),
                capture_output=True,
                text=True,
                errors="replace",
                timeout=120,
            )
            return path.name, cp.returncode, cp.stdout, cp.stderr
        except subprocess.TimeoutExpired as exc:
            out = exc.stdout if isinstance(exc.stdout, str) else (exc.stdout or b"").decode(errors="replace")
            err = exc.stderr if isinstance(exc.stderr, str) else (exc.stderr or b"").decode(errors="replace")
            return path.name, 124, out, f"{err}\nTIMEOUT after 120s in {path.name}".strip()

    # Run timing-sensitive 0.1s subprocess tests after heavy parallel modules to prevent 4-vCPU CI jitter.
    serial_names = {"test_experiment.py"}
    parallel_files = [p for p in test_files if p.name not in serial_names]
    serial_files = [p for p in test_files if p.name in serial_names]

    workers = max(1, min(len(parallel_files), os.cpu_count() or 6))
    failures = []
    total_tests = 0
    with ThreadPoolExecutor(max_workers=workers) as pool:
        results = list(pool.map(_run_module, parallel_files))
    for p in serial_files:
        results.append(_run_module(p))
    results.sort(key=lambda r: r[0])
    for name, rc, out, err in results:
        combined = ((out or "") + "\n" + (err or "")).strip()
        m = re.search(r"Ran (\d+) tests? in", combined)
        count = int(m.group(1)) if m else 0
        total_tests += count
        if rc != 0:
            failures.append((name, rc, combined))
        else:
            print(f"unittest {name}: OK ({count} tests)")
    if failures:
        for name, rc, combined in failures:
            print(f"\nFAIL: {name} (rc={rc})\n{combined}", file=sys.stderr)
        raise subprocess.CalledProcessError(failures[0][1], ["unittest", failures[0][0]])
    print(f"Ran {total_tests} tests across {len(test_files)} modules — OK")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument(
        "--live", action="store_true", help="also run non-window hardware probes"
    )
    parser.add_argument(
        "--bin-dir",
        type=Path,
        help="create a new /tmp/matebook14-native-* directory with compiled probes",
    )
    args = parser.parse_args()
    build_root = os.environ.get("OUT_DIR")
    if build_root:
        build_root = Path(build_root).resolve()
        if build_root.parent != Path("/tmp").resolve() or not (
            build_root.name.startswith("matebook14-native-")
            or build_root.name in ("matebook14-ab-build", "s0ix-worktree-out")
        ):
            parser.error("isolated temporary OUT_DIR required")
        build_root.mkdir(mode=0o700, exist_ok=True)

    probe_cache_dir = default_probe_cache_dir()
    with tempfile.TemporaryDirectory(
        prefix="matebook14-native-verify-", dir=build_root or "/tmp"
    ) as temp:
        tmp = Path(temp)
        mod_cache = default_module_cache_dir(tmp / "modules")
        os.environ.update(
            PATH=str(Path.home() / ".local/bin") + ":" + os.environ["PATH"],
            TMPDIR=temp,
            OUT_DIR=str(build_root or tmp / "driver"),
            PYTHONDONTWRITEBYTECODE="1",
            CLANG_MODULE_CACHE_PATH=str(mod_cache),
        )

        sources = sorted(Path("tools") / path for path in probes.SOURCES.values())
        if set(sources) != set(Path("tools").glob("*/*.[cm]")):
            raise ValueError("probe manifest and tool sources differ")

        def _build_acpi():
            run(sys.executable, "-B", board / "acpi/build_acpi.py", tmp / "acpi")

        def _validate_oc_profiles():
            profiles = sorted((oc / "profiles").glob("*.json"))
            plist_paths = []
            for profile in profiles:
                path = tmp / (profile.stem + ".plist")
                path.write_bytes(plistlib.dumps(compose(profile.stem)))
                plist_paths.append(path)
            with ThreadPoolExecutor(max_workers=max(1, min(len(plist_paths), os.cpu_count() or 6))) as oc_pool:
                list(oc_pool.map(lambda p: run("ocvalidate", p), plist_paths))

        def _build_driver():
            if build_root and build_root.name == "s0ix-worktree-out":
                # The standalone driver builder only accepts matebook14-* output paths.
                # Run its host test in this isolated directory without changing that guard.
                if any(os.getenv(k) for k in ("LILU", "MKSDK", "VSMC_SDK")):
                    parser.error("SDK link requires a matebook14-native-* build root")
                driver = ROOT / "drivers/FLMHPlatform"
                run(
                    "clang++", "-I.", "-Wall", "-Werror", "-std=c++17",
                    "tests/test_flmh_platform.cpp", "-o", tmp / "test", cwd=driver,
                )
                run(tmp / "test")
            else:
                run("bash", "drivers/FLMHPlatform/build.sh")

        def _compile_all_probes():
            workers = max(1, min(len(sources), os.cpu_count() or 6))
            with ThreadPoolExecutor(max_workers=workers) as p_pool:
                exes = list(p_pool.map(lambda s: compile_tool(s, probe_cache_dir), sources))
            return {probes.product(src): exe for src, exe in zip(sources, exes)}

        def _trust_audit():
            run(sys.executable, "-B", "drivers/integrations/trust/audit.py")

        # Compile probes first (or in parallel with offline checks) so any cache hits are immediate.
        with ThreadPoolExecutor(max_workers=6) as top_pool:
            fut_probes = top_pool.submit(_compile_all_probes)
            fut_acpi = top_pool.submit(_build_acpi)
            fut_oc = top_pool.submit(_validate_oc_profiles)
            fut_driver = top_pool.submit(_build_driver)
            fut_trust = top_pool.submit(_trust_audit)
            fut_docs = top_pool.submit(check_docs)

            # Wait for probes and background builds first so unit tests run with warm cache and zero CPU contention.
            tool_map = fut_probes.result()

            def _self_check(item):
                key, flag = item
                name = probes.product(probes.source_path(key))
                result = json.loads(subprocess.check_output([tool_map[name], flag]))
                if key == "audio":
                    if not (
                        result["synthetic"] and result["late"] == 1 and result["cycles"] == 1000
                        and result["overloads"] == 0 and result["period_p99_us"] <= result["period_p999_us"]
                        and abs(result["max_deviation_us"] - result["period_us"]) < 1
                    ):
                        raise ValueError(result)
                print(result)

            for item in [("drag", "--headless-check"), ("hid", "--self-check"), ("audio", "--self-check")]:
                _self_check(item)

            for fut in (fut_acpi, fut_oc, fut_driver, fut_trust, fut_docs):
                fut.result()

            run_unittest_parallel()

        if args.live:
            for key in ("memory", "pixel", "gpu", "audio"):
                name = probes.product(probes.source_path(key))
                run(tool_map[name], "--quick", "--json")
            for name in ("scheduler_qos_bench", "ui_smoothness_6layer"):
                run(
                    sys.executable,
                    "-B",
                    Path("tools/perf-suite") / (name + ".py"),
                    "--quick",
                    "--json",
                )
        if args.bin_dir:
            target = args.bin_dir.resolve()
            if target.parent != Path("/tmp").resolve() or not target.name.startswith(
                "matebook14-native-"
            ):
                parser.error("isolated temporary directory required")
            target.mkdir(mode=0o700)
            for name, exe in tool_map.items():
                shutil.copy2(exe, target / name)
    print("PASS offline")


if __name__ == "__main__":
    main()
