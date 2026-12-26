#!/usr/bin/env python3
r"""Measure main-to-GPU completion in new processes with private driver caches.

Example (from the repository root):
  python3 matebook14-native/tools/perf-suite/bench_metal_first_frame.py \
    --plugin /path/NVMTLDriver.bundle --seed-pack A=0 \
    --seed-pack B=/Library/GPUBundles/nvmtl/seed.spvpack \
    --seed-pack C=/tmp/desktop-full.spvpack --prewarm C --repeats 3

--prewarm adds separate SPIR-V and SPIR-V + AIR replay arms. Only a successful
primer's shader records are copied into new writable directories. No Vulkan
pipeline cache, Mesa cache, process, device or drawable is reused. This is a
process-cold test, not a purge of OS file pages or Apple's compiler services.
"""
from __future__ import annotations

import argparse
from datetime import datetime, timezone
import hashlib
import json
import math
import os
from pathlib import Path
import re
import shutil
import signal
import statistics
import subprocess
import sys
import tempfile

import probe_manifest

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from hacktion_lib.paths import ROOT, _guard_output_path

WORKLOADS = ("metal", "coreimage", "mps-blur", "mps-matrix", "system", "appkit")


def cold_env(root, pack, inherited):
    """Map launcher aliases to the actual per-layer driver knobs."""
    env = {k: v for k, v in inherited.items() if not k.startswith((
        "NVMTL_", "NVK_", "NVRM_", "NAK_", "METAL2VULKAN_", "MESA_", "ANV_", "DYLD_"))}
    for layer in ("air", "spv", "vk", "mesa"):
        (root / layer).mkdir()
    env.update(NVMTL_PROCESS_ENV="1", NVMTL_NO_FPS="1", NVMTL_LOG_PATH=str(root / "driver.log"),
               NVMTL_AIRCACHE=str(root / "air"), NVMTL_SPVCACHE=str(root / "spv"),
               NVMTL_VKPCACHE=str(root / "vk"), NVMTL_SEED_CACHE="0",
               NVMTL_SEED_SPVPACK=str(pack or "0"), MESA_SHADER_CACHE_DIR=str(root / "mesa"),
               TMPDIR=str(root) + "/")
    return env


def parse_packs(specs):
    packs = {}
    for spec in specs:
        label, sep, path = spec.partition("=")
        if not sep or not re.fullmatch(r"[A-Za-z0-9_-]+", label) or label in packs or not path:
            raise ValueError("expected unique --seed-pack LABEL=/path or LABEL=0")
        packs[label] = None if path == "0" else Path(path).expanduser().resolve(strict=True)
        if packs[label] and not packs[label].is_file():
            raise ValueError(f"not a seed file: {path}")
    return packs


def sha256(path):
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def copy_records(source, target, air):
    counts = {}
    for layer, pattern in [("spv", "*.c3.spv"), ("air", "*.ll")]:
        if layer == "air" and not air:
            continue
        (target / layer).mkdir(exist_ok=True)
        files = [f for f in (source / layer).glob(pattern) if f.is_file() and not f.is_symlink()]
        for f in files:
            shutil.copyfile(f, target / layer / f.name)
        counts[layer] = len(files)
    return counts


def run_child(command, env, timeout):
    # The launcher spawns the actual probe. Reap both on timeout.
    with subprocess.Popen(command, env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                          text=True, errors="replace", start_new_session=True) as proc:
        try:
            out, err = proc.communicate(timeout=timeout)
        except subprocess.TimeoutExpired:
            try:
                os.killpg(proc.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            _, err = proc.communicate()
            return {"error": "timeout"}, err
        try:
            row = json.loads(out)
            if not isinstance(row, dict):
                raise ValueError
        except ValueError:
            row = {"error": f"invalid probe output (exit {proc.returncode})"}
        if proc.returncode:
            row.setdefault("error", f"exit {proc.returncode}")
        return row, err


def validate(row, work, plugin, pack):
    if "error" in row:
        return
    if (row.get("workload") != work or not isinstance(row.get("driver"), str) or
            Path(row["driver"]).resolve() != plugin / "Contents/MacOS/NVMTLDriver"):
        row["error"] = "wrong workload or driver image"
    elif row.get("spvpack_mapped") is not bool(pack):
        row["error"] = "no confirmation of requested seed state"
    elif (not isinstance(row.get("pixel_sha256"), str) or
          not re.fullmatch("[0-9a-f]{64}", row["pixel_sha256"]) or
          type(row.get("first_frame_ms")) not in (int, float) or
          not math.isfinite(row["first_frame_ms"]) or row["first_frame_ms"] <= 0 or
          not all(isinstance(row.get(k), bool) for k in ("libLLVM_mapped", "libnvmtl_translate_mapped"))):
        row["error"] = "incomplete probe evidence"


def summarize(rows):
    """Keep failed trials and invalidate unequal output across seed arms."""
    hashes = {}
    result = {}
    for row in rows:
        if "error" not in row:
            hashes.setdefault(row["workload"], set()).add(row["pixel_sha256"])
    for row in rows:
        if len(hashes.get(row["workload"], ())) > 1:
            row.setdefault("error", "output hash drift across trials or seed arms")
        result.setdefault(row["arm"], {}).setdefault(row["workload"], []).append(row)
    for groups in result.values():
        for work, trials in groups.items():
            good = [r for r in trials if "error" not in r]
            ms = [r["first_frame_ms"] for r in good]
            groups[work] = {
                "samples": len(trials), "passed": len(good),
                "median_ms": round(statistics.median(ms), 3) if ms else None,
                **{k: sum(bool(r[k]) for r in good) if good and all(r.get(k) is not None for r in good)
                   else None for k in ("libLLVM_mapped", "libnvmtl_translate_mapped", "spvpack_hit",
                                       "specialized_hit", "cache_hit")},
            }
    return result


def benchmark(args, packs, path):
    source = HERE.parent / probe_manifest.source_path("cold_first_frame")
    exe = path / probe_manifest.product(source)
    subprocess.run(probe_manifest.compile_command(source, exe), check=True)
    launch = [ROOT / "hacktion", "run", "--plugin", args.plugin, "--interpose-dir", path, "--", exe]

    def run(label, work, iteration, replay="", prime=False):
        arm = label + replay
        sample = f"{arm}-{work}-{iteration}"
        with tempfile.TemporaryDirectory(prefix=sample + "-", dir=path) as tmp:
            root = Path(tmp)
            env = cold_env(root, packs[label], os.environ)
            profile = path / "prewarm" / work
            if prime:
                profile.mkdir(parents=True)
            copied = copy_records(profile, root, replay.endswith("+air")) if replay else {}
            started = datetime.now(timezone.utc).isoformat(timespec="seconds")
            load = os.getloadavg()[0]
            row, err = run_child([*launch, work], env, args.timeout)
            validate(row, work, args.plugin, packs[label])
            if prime and "error" not in row:
                row["captured"] = copy_records(root, profile, True)
            if args.logs:
                (path / f"{sample}.stderr").write_text(err)
                if (root / "driver.log").is_file():
                    shutil.copyfile(root / "driver.log", path / f"{sample}.log")
            if "error" in row:
                row["stderr"] = err[-1000:]
            return dict(row, workload=work, arm=arm, iteration=iteration, preloaded=copied,
                        started_utc=started, load_1m=round(load, 2))

    arms = [(label, "") for label in packs]
    primers = []
    if args.prewarm:
        for work in args.workloads:
            primers.append(run(args.prewarm, work, "primer", prime=True))
        if any("error" in r for r in primers):
            raise ValueError(f"prewarm failed: {[r for r in primers if 'error' in r]}")
        arms.extend([(args.prewarm, "+spv"), (args.prewarm, "+spv+air")])
    rows = []
    for i in range(args.repeats):
        for j, work in enumerate(args.workloads):
            # Rotate arm order to spread out launch-order and thermal effects.
            first = (i+j) % len(arms)
            for label, replay in arms[first:] + arms[:first]:
                rows.append(run(label, work, i+1, replay))
    return {"schema": 1, "metric": "main_to_gpu_completion_ms", "plugin": str(args.plugin),
            "driver_sha256": sha256(args.plugin / "Contents/MacOS/NVMTLDriver"),
            "seeds": {k: {"path": str(v), "sha256": sha256(v)} if v else None for k, v in packs.items()},
            "log_dir": str(path) if args.logs else None, "primers": primers,
            "summary": summarize(rows), "trials": rows}


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--plugin", type=Path, required=True)
    parser.add_argument("--seed-pack", action="append", metavar="LABEL=PATH",
                        help="repeat to compare packs, 0 disables the pack (default NVMTL_SEED_PACK or 0)")
    parser.add_argument("--prewarm", metavar="LABEL", help="add two replay arms using this pack's primer")
    parser.add_argument("--workloads", choices=WORKLOADS, nargs="+", default=WORKLOADS)
    parser.add_argument("--repeats", type=int, default=3)
    parser.add_argument("--timeout", type=float, default=90)
    parser.add_argument("--cache-dir", type=Path, default=os.getenv("NVMTL_CACHE_DIR") or tempfile.gettempdir())
    parser.add_argument("--logs", action="store_true", help="keep logs, primer records and executables under --cache-dir")
    args = parser.parse_args()
    try:
        if args.repeats < 1 or not 0 < args.timeout < math.inf or len(set(args.workloads)) != len(args.workloads):
            raise ValueError("expected positive repeats/timeout and distinct workloads")
        args.plugin = args.plugin.expanduser().resolve(strict=True)
        if not (args.plugin / "Contents/MacOS/NVMTLDriver").is_file():
            raise ValueError("invalid NVMTLDriver bundle")
        packs = parse_packs(args.seed_pack or ["default=" + (os.getenv("NVMTL_SEED_PACK") or "0")])
        if args.prewarm is not None and args.prewarm not in packs:
            raise ValueError("--prewarm must name an existing seed arm")
        root = _guard_output_path(args.cache_dir, "cache directory", forbid_active_repos=True)
        root.mkdir(parents=True, exist_ok=True)
        path = Path(tempfile.mkdtemp(prefix="cold-frame-", dir=root))
        try:
            result = benchmark(args, packs, path)
        finally:
            if not args.logs:
                shutil.rmtree(path)
    except (OSError, ValueError, subprocess.CalledProcessError) as exc:
        parser.error(str(exc))
    print(json.dumps(result, indent=2, sort_keys=True, allow_nan=False))
    return int(any("error" in row for row in result["trials"]))


if __name__ == "__main__":
    sys.exit(main())
