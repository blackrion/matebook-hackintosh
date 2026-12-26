#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Run the 21-pixel probe and the complete VT gate with process-local ANV selection."""
import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
TOOLS = ROOT / "matebook14-native/tools"
VT = HERE.parent / "videotoolbox"
INSTALLED = Path("/Library/GPUBundles/nvmtl")
ANV = "libvulkan_intel.dylib"
VT_LIBS = ("libavcodec.63.dylib", "libavutil.61.dylib", "libintelxeav1dec.dylib", "libintelxevenc.dylib")
VT_TOOLS = ("vtdec", "vtencq", "vtenctest")
DYLD = re.compile(r"^dyld\[(\d+)\]: (?:<[^>]+> )?(/[^\r\n]+)$", re.M)


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def check_image(log, candidate, sha):
    # DYLD_PRINT_LIBRARIES reports /private/tmp even for a /tmp request.
    # Do not accept an application echoing a path or a second copy with the same hash.
    images = [(pid, Path(path).resolve()) for pid, path in DYLD.findall(log) if path.endswith("/" + ANV)]
    if len(images) != 1 or images[0][1] != candidate:
        raise RuntimeError(f"expected only {candidate}, dyld reported {images}")
    if candidate.is_symlink() or digest(candidate) != sha:
        raise RuntimeError(f"candidate SHA256 changed: {candidate}")
    return int(images[0][0])


def module(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    result = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(result)
    return result


def write_json(path, data):
    path.write_text(json.dumps(data, indent=2, sort_keys=True, allow_nan=False) + "\n")


def run_logged(cmd, log, **kwargs):
    with log.open("w") as output:
        result = subprocess.run(cmd, timeout=120, stdout=output, stderr=subprocess.STDOUT, **kwargs)
    if result.returncode:
        detail = log.read_text(errors="replace").strip().splitlines()
        raise RuntimeError(f"{log.name}: {detail[-1] if detail else 'exit ' + str(result.returncode)}")


def stage_candidate(args, work, report):
    src = args.library.resolve(strict=True)
    verify = [HERE / "verify-anv.sh", src]
    if args.ufence:
        verify.append("--expect-ufence")
    run_logged(verify, work / "verify.log")
    if args.plugin:
        args.plugin = args.plugin.resolve(strict=True)
        if not (args.plugin / "Contents/MacOS/NVMTLDriver").is_file():
            raise FileNotFoundError(f"not an NVMTLDriver.bundle: {args.plugin}")
    if args.vt_stack:
        args.vt_stack = args.vt_stack.resolve(strict=True)
        for name in (*VT_LIBS, *VT_TOOLS, "SHA256SUMS"):
            if not (args.vt_stack / name).is_file():
                raise FileNotFoundError(f"missing VT stack file: {args.vt_stack / name}")
    stage = work / "nvmtl"
    stage.mkdir()
    candidate = stage / ANV
    sha = digest(src)
    shutil.copyfile(src, candidate)
    if digest(candidate) != sha or f"sha256={sha}" not in (work / "verify.log").read_text():
        raise RuntimeError("verified and staged SHA256 differ")
    manifest = json.loads((HERE.parent / "user/vulkan-loader/intel_icd.x86_64.json").read_text())
    manifest["ICD"]["library_path"] = str(candidate)
    icd = work / "intelxe_icd.json"
    write_json(icd, manifest)
    env = dict(NVMTL_PROCESS_ENV="1", NVMTL_ICD_LIB=str(candidate), INTELXE_VK_ICD=str(candidate),
               INTELXE_ANV=str(candidate), VK_DRIVER_FILES=str(icd), VK_ICD_FILENAMES=str(icd),
               ANV_UFENCE="1" if args.ufence else "0", DYLD_LIBRARY_PATH=str(stage), DYLD_PRINT_LIBRARIES="1",
               NVMTL_LOG_PATH=str(work / "nvmtl.log"))
    for var in ("MESA_SHADER_CACHE_DIR", "NVMTL_SPVCACHE", "NVMTL_AIRCACHE", "NVMTL_VKPCACHE"):
        cache = work / var.lower()
        cache.mkdir()
        env[var] = str(cache)
    report.update(source=str(src), sha256=sha, candidate=str(candidate), icd=str(icd), environment=env,
                  plugin=str(args.plugin) if args.plugin else None, vt_stack=str(args.vt_stack or INSTALLED),
                  quick=args.quick, probes=["metal_pixel_regression", "mtl_media_gate.py"])
    return candidate, env


def pixel(work, candidate, overrides, plugin, report):
    manifest = module("probe_manifest", TOOLS / "perf-suite/probe_manifest.py")
    binary = work / "metal_pixel_regression"
    cmd = manifest.compile_command(TOOLS / manifest.source_path("pixel"), binary)
    run_logged(cmd, work / "compile-pixel.log")
    run_logged(["codesign", "-f", "-s", "-", binary], work / "sign-pixel.log")
    env = {k: v for k, v in os.environ.items() if not k.startswith(
        ("DYLD_", "NVMTL_", "INTELXE", "ANV_", "MESA_", "VK_"))}
    env.update(overrides)
    if plugin:
        # Same interposer as hacktion run, but no intervening /usr/bin/env
        # that could strip dyld variables before the test process starts.
        sys.path.insert(0, str(TOOLS))
        from hacktion_lib.plugin_run import ensure_interpose_dylib
        env.update(NVMTL_BUNDLE=str(plugin), NVMTL_ENABLE="1",
                   DYLD_INSERT_LIBRARIES=str(ensure_interpose_dylib(work / "interpose")))
    log = work / "pixel.dyld.log"
    with log.open("w") as err:
        result = subprocess.run([binary], env=env, cwd=work, text=True, stdout=subprocess.PIPE,
                                stderr=err, timeout=120)
    (work / "pixel.json").write_text(result.stdout)
    text = log.read_text(errors="replace")
    pid = check_image(text, candidate, report["sha256"])
    if plugin:
        loaded = [Path(p).resolve() for _, p in DYLD.findall(text) if p.endswith("/Contents/MacOS/NVMTLDriver")]
        if loaded != [(plugin / "Contents/MacOS/NVMTLDriver").resolve()] or not re.search(
                r"^interpose: device (?!\(none\)).+ from " + re.escape(str(plugin)) + "$", text, re.M):
            raise RuntimeError(f"requested Metal plugin not confirmed: {loaded}")
    data = json.loads(result.stdout)
    report["pixel"] = dict(data, pid=pid, exit_code=result.returncode)
    if result.returncode or data.get("passed") != 21 or data.get("failed") != []:
        raise RuntimeError("metal_pixel_regression did not pass all 21 cases")


def stage_vt(work, stage, stack):
    # Keep the caller's VT stack and its original manifest untouched. No
    # other ANV copy in that directory can supersede the selected candidate.
    # Installed files can have system flags (chflags requires privileges).
    # Preserve the signed bytes, never privileged flags or ownership.
    for name in VT_LIBS:
        shutil.copyfile((stack or INSTALLED) / name, stage / name)
    if stack:
        for name in VT_TOOLS:
            shutil.copyfile(stack / name, stage / name)
            (stage / name).chmod(0o755)
        shutil.copyfile(stack / "SHA256SUMS", stage / "SHA256SUMS")
    else:
        for tool in VT_TOOLS:
            src = VT / ("encoder" if tool == "vtenctest" else "tests") / (tool + ".m")
            cmd = ["clang", "-arch", "x86_64", "-mmacosx-version-min=15.0", "-O2", "-fobjc-arc",
                   "-Wno-deprecated-declarations", src, "-o", stage / tool]
            for framework in ("Foundation", "CoreMedia", "CoreVideo", "VideoToolbox", "Metal", "AVFoundation"):
                cmd.extend(["-framework", framework])
            run_logged(cmd, work / ("compile-" + tool + ".log"))
            run_logged(["codesign", "-f", "-s", "-", stage / tool], work / ("sign-" + tool + ".log"))
        (stage / "SHA256SUMS").write_text("".join(
            f"{digest(stage / name)}  {name}\n" for name in (*VT_LIBS, *VT_TOOLS)))


def media(work, candidate, overrides, args, report):
    stage = candidate.parent
    stage_vt(work, stage, args.vt_stack)
    gate = module("mtl_media_gate", VT / "tests/mtl_media_gate.py")
    # The stock gate pins both check_images and the reported ANV hash to
    # INSTALLED. Bind that expected directory in this private module only.
    # --stack still verifies all VT signatures, checksums and exact image paths.
    gate.INSTALLED = stage
    out = work / "media"
    out.mkdir()
    pids = {}
    report["media"] = {"directory": str(out), "verified_pids": pids}

    class CandidateGate(gate.Gate):
        def run(self, name, cmd, *a, **kw):
            try:
                return super().run(name, cmd, *a, **kw)
            finally:
                if cmd[0] in ("./vtencq", "./vtdec"):
                    log = (out / (name + ".log")).read_text(errors="replace")
                    pids[name] = check_image(log, candidate, report["sha256"])

    local = Path.home() / ".local/bin/ffmpeg"
    ffmpeg = str(local) if local.is_file() else shutil.which("ffmpeg")
    if not ffmpeg:
        raise FileNotFoundError("mtl_media_gate.py requires ffmpeg and ffprobe")
    probe = CandidateGate(out, ffmpeg, args.quick, stage)
    # Gate.__init__ strips INTELXE_* and DYLD_*. Gate.run itself supplies
    # DYLD_LIBRARY_PATH=stack and DYLD_PRINT_LIBRARIES=1 only to vtencq/vtdec.
    probe.env.update({k: v for k, v in overrides.items() if not k.startswith("DYLD_")})
    try:
        code = probe.execute()
    finally:
        write_json(out / "report.json", probe.report)
    (out / "report.md").write_text(gate.markdown(probe.report))
    summary = report["media"]
    summary.update({k: probe.report[k] for k in ("status", "errors", "gaps", "av1_software")})
    summary.update(exit_code=code, verified_runs=len(pids), decode_cases=len(probe.report["decode"]))
    summary["encode"] = {row["case"]: {k: row[k] for k in ("frames", "target_kbps", "kbps", "rate_status")}
                         for row in probe.report["encode"]}
    if "before" in probe.report:
        summary["counter_delta"] = {k: probe.report["after"][k] - v for k, v in probe.report["before"].items()}
    if code in (0, 3) and (not pids or probe.report["sha256"]["libvulkan_intel"] != report["sha256"]):
        raise RuntimeError("media gate did not prove candidate identity")
    return code


def main():
    parser = argparse.ArgumentParser(prog="test-anv-live.sh", description=__doc__)
    parser.add_argument("library", type=Path, help="candidate libvulkan_intel.dylib")
    parser.add_argument("--plugin", type=Path, help="explicit NVMTLDriver.bundle for the pixel probe")
    parser.add_argument("--vt-stack", type=Path, help="verified build-stack.sh output (default: installed VT copies)")
    parser.add_argument("--quick", action="store_true", help="short VT gate, all 21 pixel cases")
    parser.add_argument("--ufence", action="store_true", help="require compiled support and set ANV_UFENCE=1")
    parser.add_argument("--dry-run", action="store_true", help="verify, copy and emit the ICD and plan, no GPU work")
    parser.add_argument("--output-root", type=Path, default=Path("/tmp"), help="existing directory under /tmp")
    args = parser.parse_args()
    root = args.output_root.resolve()
    if not root.is_dir() or not root.is_relative_to(Path("/tmp").resolve()) or ":" in str(root):
        parser.error("--output-root must be an existing directory under /tmp without ':'")
    work = Path(tempfile.mkdtemp(prefix="anv-live-", dir=root))
    report = {"directory": str(work), "status": "failed", "dry_run": args.dry_run}
    code = 1
    try:
        candidate, env = stage_candidate(args, work, report)
        if args.dry_run:
            report["status"], code = "dry-run", 0
        else:
            os.environ.update(TMPDIR=str(work), CLANG_MODULE_CACHE_PATH=str(work / "modules"))
            run_logged([ROOT / "hacktion", "counters"], work / "counters.log", cwd=ROOT)
            pixel(work, candidate, env, args.plugin, report)
            code = media(work, candidate, env, args, report)
            report["status"] = report["media"]["status"]
    except (OSError, RuntimeError, subprocess.SubprocessError, ValueError) as exc:
        report["error"] = str(exc)
        if isinstance(exc, FileNotFoundError):
            code, report["status"] = 2, "unavailable"
    report["exit_code"] = code
    write_json(work / "summary.json", report)
    print(json.dumps(report, sort_keys=True, allow_nan=False))
    return code


if __name__ == "__main__":
    sys.exit(main())
