# SPDX-License-Identifier: MIT
"""Bounded offline checks. Do not execute staged code or sibling builds."""
from concurrent.futures import ThreadPoolExecutor
import plistlib
import shutil
import tempfile
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import re
import signal
import stat
import subprocess
import sys

HERE = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(HERE))
from scripts.output import BASE, publish
from usb_manifest import audit_oc_config as oc, verify_stack_bundle as stack
from usb_manifest.verify_stack_bundle import SOURCE_ONLY, directory, locate, inspect, require, GATES, default_start

SCRIPTS = {
    "platform": ["run_platform_audit.sh", "verify_native_all.sh"],
    "metal": ["regress_stage1_fast.sh", "build_stage1_compute.sh"],
    "kext": ["verify_abi_and_build.sh", "stage_usb_package.sh"],
    "media": ["build_stage2_media.sh", "build_stage2_avd.sh", "stage_usb_media.sh"],
    "input": ["verify_input.sh", "stage_usb_input.sh"],
}
PYTHON = [sys.executable, "-B", "-Werror"]


def source(group, root):
    license_name = source_metadata(group, root)
    for name in SCRIPTS[group]:
        script = root / ("native-" + group) / "scripts" / name
        subprocess.run(["/bin/bash", "-n", script], check=True, timeout=5)
    return license_name


def source_metadata(group, root):
    folder = root / ("native-" + group)
    readme = (folder/"README.md").read_text()
    require(readme.strip(), "empty README")
    for name in SCRIPTS[group]:
        script = folder/"scripts"/name
        require("SPDX-License-Identifier: MIT" in script.read_text(), "missing MIT tag " + name)
    license_path = folder/"LICENSE"
    license_text = " ".join(license_path.read_text().split())
    reference = " ".join((HERE/"LICENSE").read_text().splitlines()[4:]).split()
    require(license_text.split()[-len(reference):] == reference,
            "MIT terms differ from platform license")
    require(license_text.startswith("MIT License") and "Permission is hereby granted, free of charge" in license_text
            and 'THE SOFTWARE IS PROVIDED "AS IS"' in license_text
            and license_text.endswith("DEALINGS IN THE SOFTWARE."), "invalid MIT license")
    return "MIT"


def complete_manifest(root):
    # Reject unlisted files and duplicate entries before inspecting the tier plan.
    files = {}
    for folder, dirs, names in os.walk(root, onerror=lambda exc: require(False, str(exc))):
        for d in dirs:
            directory(Path(folder)/d)
        for name in names:
            path = Path(folder)/name
            info = path.lstat()
            require(stat.S_ISREG(info.st_mode) and info.st_nlink == 1, "unsafe staged file")
            files[str(path.relative_to(root))] = path
    sums = files.pop("SHA256SUMS").read_bytes()
    require(files, "empty stage")
    for line in sums.decode().splitlines():
        match = re.fullmatch(r"([0-9a-f]{64})  (?:\./)?(.+)", line)
        require(match and match[2] in files, "invalid manifest entry")
        digest = hashlib.sha256()
        with files.pop(match[2]).open("rb") as stream:
            for block in iter(lambda: stream.read(1024 * 1024), b""):
                digest.update(block)
        require(digest.hexdigest() == match[1], "SHA256 mismatch")
    require(not files, "incomplete manifest")
    return hashlib.sha256(sums).hexdigest()


def stage(group, tmp):
    try:
        (tmp/f"native-{group}-usb-stage").lstat()
    except FileNotFoundError:
        return dict(status="not_staged_in_tmp", hint=f"请先生成 {tmp}/native-{group}-usb-stage/")
    root = locate(group, tmp)
    report = dict(path=str(root))
    if group in GATES:
        report["default_start"] = default_start(group)
    try:
        digest = complete_manifest(root) if group == "metal" else inspect(root, group, set(), set(), report)
    except (ValueError, subprocess.SubprocessError) as exc:
        if group == "metal":
            raise
        report.update(status="failed", error=str(exc))
    else:
        report.update(status="verified", manifest_sha256=digest)
        if group == "platform":
            report["kdk_claim"] = "unchecked" if SOURCE_ONLY else "verified"
    return report


def step(cmd, timeout):
    with subprocess.Popen(cmd, start_new_session=True, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, text=True) as proc:
        try:
            stdout, stderr = proc.communicate(timeout=timeout)
        except subprocess.TimeoutExpired:
            try:
                os.killpg(proc.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            proc.communicate()
            return dict(status="timeout", limit_s=timeout)
        if proc.returncode:
            return dict(status="failed", error=(stderr or stdout)[-1500:])
        return dict(status="passed", output=stdout, detail=stderr[-300:])


def module(group):
    result = {}
    try:
        result["license"] = source(group, HERE.parent)
        result["source"] = "checked"
    except (OSError, ValueError, subprocess.SubprocessError) as exc:
        result.update(source="failed", error=str(exc))
    try:
        result["stage"] = (dict(status="not_applicable") if group == "metal" else stage(group, Path("/tmp")))
    except (OSError, ValueError, KeyError) as exc:
        result["stage"] = dict(status="failed", error=str(exc))
    return result


def check_sources(tier, plan, sums, tmp):
    """Bind the assembled files to the current isolated packages and newest media review."""
    sources = {}
    expected = {}
    groups = oc.GROUPS[:tier] + (("media",) if tier == 3 else ())
    for group in groups:
        root = locate(group, tmp) if group == "media" else tmp/f"native-{group}-usb-stage-isolated"
        digest = stack.manifest(root, group)
        require(plan.get(group+"_manifest_sha256") == digest, "stale tier source "+group)
        sources[group] = digest
        for line in (root/"SHA256SUMS").read_text().splitlines():
            sha, name = line.split("  ", 1)
            name = name.removeprefix("./")
            if name in (*stack.IMPORT_MAPS, "Discovery.md", "discovery.txt"):
                folder = "Evidence"
            elif "/" in name:
                folder = "Kexts" if name.split("/")[0].endswith(".kext") else "Bundles"
            else:
                continue
            expected[folder+"/"+name] = sha
        require(hashlib.sha256((root/"SHA256SUMS").read_bytes()).hexdigest() == digest,
                "source changed during audit "+group)
    actual = {k: v for k, v in sums.items() if k.startswith(("Kexts/", "Bundles/", "Evidence/"))}
    require(actual == expected, "tier payload differs from source SHA256SUMS")
    return sources


def simulate_oc(tier, path, source_root=None):
    """Audit a disposable config against the assembled delta. Never load its drivers."""
    try:
        digest = complete_manifest(directory(path))
        plan, sums = oc.review(path, tier)
        sources = check_sources(tier, plan, sums, source_root) if source_root else {}
        rows = list(plan["kernel_enable"].values())
        checks = []
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for folder in ("ACPI", "Kexts"):
                shutil.copytree(path/folder, root/folder, symlinks=True)
            # Stand-ins for retained drivers that are absent from the delta.
            keep = dict(oc.KEEP) if tier == 1 else {}
            if tier == 2:
                keep.update({k: oc.KEEP[k] for k in ("IntelXe", "IntelXeFB")})
                keep.update(IntelHybridCores="mock.IntelHybridCores", S0ixStandby="mock.S0ixStandby")
            for name, ident in keep.items():
                contents = root/"Kexts"/(name+".kext")/"Contents"
                (contents/"MacOS").mkdir(parents=True)
                (contents/"MacOS"/name).write_bytes(b"simulation")
                (contents/"Info.plist").write_bytes(plistlib.dumps(dict(
                    CFBundleIdentifier=ident, CFBundleExecutable=name)))
                rows.append(dict(Enabled=True, BundlePath=name+".kext", Arch="x86_64",
                                 PlistPath="Contents/Info.plist", ExecutablePath="Contents/MacOS/"+name))
            config = root/"config.plist"
            tables = [dict(Enabled=True, Path=k) for k in plan["acpi_enable"]]
            data = dict(ACPI=dict(Add=tables), Kernel=dict(Add=rows))
            config.write_bytes(plistlib.dumps(data))
            oc.audit(tier, config, root, path, checks)
            if tier == 2:
                check_2e(data)
            require(all(ok for ok, _ in checks), " | ".join(msg for ok, msg in checks if not ok))
        return dict(status="passed", simulated=True, sources=sources, files=len(sums), manifest_sha256=digest,
                    drivers=list(plan["kernel_enable"]), retained_stubs=list(keep),
                    checks=len(checks), live_boot_verified=False)
    except oc.ERRORS as exc:
        return dict(status="failed", error=str(exc), simulated=True, live_boot_verified=False)


def check_2e(data):
    enabled = {Path(name).stem.casefold() for name in oc.enabled(data, "Kernel", "BundlePath")}
    require({"intelhybridcores", "s0ixstandby"} <= enabled, "Tier 2E missing retained driver")
    require(not enabled.intersection({"cpufriend", "cpufrienddataprovider", "nvmefix", "cputscsync"}),
            "Tier 2E retired driver enabled")


def check_command(name, args, limit):
    result = step(PYTHON + args, limit)
    output = result.pop("output", "")
    if result["status"] == "passed":
        if name in ("ast", "analyzer"):
            try:
                metrics = json.loads(output)
                metrics.pop("results", None)
                result["metrics"] = metrics
            except (ValueError, AttributeError, TypeError) as exc:
                return dict(status="failed", error=str(exc))
        elif name == "cdb":
            match = re.fullmatch(r"(\d+) compile commands \((\d+) native\)", output.strip())
            if not match:
                return dict(status="failed", error="unexpected CDB summary")
            result["metrics"] = dict(commands=int(match[1]), native=int(match[2]))
    return result


def main():
    tools = HERE.parent/"scripts"
    jobs = {
        "tests": (["-m", "unittest", "discover", "-s", str(HERE)], 90),
        "four_ssdt": ([HERE/"acpi/verify_minimal_set.py"], 45),
        "usb_stack": ([HERE/"usb_manifest/verify_stack_bundle.py"], 180),
        "oc_patch_plan": ([HERE/"usb_manifest/oc_patch_plan.py"], 180),
        "cdb": ([tools/"gen_native_cdb.py", "--check"], 30),
        "ast": ([tools/"run_native_ast_lint.py", "--strict", "--json"], 30),
        "analyzer": ([tools/"run_native_analyzer.py", "--strict", "--json"], 180),
    }
    modules = {}
    with ThreadPoolExecutor(max_workers=8) as pool:
        pending = {name: pool.submit(check_command, name, *args) for name, args in jobs.items()}
        for tier, label in enumerate(("tier1", "tier2e", "tier3"), 1):
            pending[label] = pool.submit(simulate_oc, tier, Path(f"/tmp/native-tier{tier}-usb-stage"), Path("/tmp"))
        sources = {group: pool.submit(step, PYTHON + [__file__, group], 90) for group in SCRIPTS}
        for group, future in sources.items():
            check = future.result()
            modules[group] = json.loads(check["output"]) if check["status"] == "passed" else check
        checks = {name: future.result() for name, future in pending.items()}
    failed = any(c["status"] != "passed" for c in checks.values()) or any(
        m.get("source") != "checked" or m.get("stage", {}).get("status") == "failed"
        for m in modules.values())
    if SOURCE_ONLY:
        checks["kdk"] = dict(status="skipped", reason="FLMH_SOURCE_ONLY")
    incomplete = SOURCE_ONLY or modules["platform"].get("stage", {}).get("kdk_claim") != "verified"
    incomplete |= any(m.get("license") != "MIT" or m.get("stage", {}).get("status") == "not_staged_in_tmp"
                     for m in modules.values())
    status = "failed" if failed else "incomplete" if incomplete else "passed"
    report = dict(status=status, offline_ready=status == "passed", live_boot_verified=False,
                  checkout=str(HERE.parent), utc=datetime.now(timezone.utc).isoformat(), modules=modules, checks=checks)
    path = BASE/"FULL_NATIVE_STATUS.json"
    publish(path, json.dumps(report, indent=2, ensure_ascii=False) + "\n")
    for group, result in modules.items():
        package = result.get("stage", {})
        print(group, result.get("license", result.get("error")), package.get("status"),
              package.get("error", package.get("hint", "")))
    for name, result in checks.items():
        if result["status"] != "passed":
            print(name, result["status"], result.get("error", result.get("reason", "")))
    print(status, path)
    return int(status != "passed")


if __name__ == "__main__":
    if len(sys.argv) == 2:
        print(json.dumps(module(sys.argv[1])))
    else:
        sys.exit(main())
