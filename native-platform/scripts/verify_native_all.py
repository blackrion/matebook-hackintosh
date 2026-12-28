# SPDX-License-Identifier: MIT
"""Bounded offline checks. Do not execute staged code or sibling builds."""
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
from usb_manifest.audit_oc_config import review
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
    folder = root / ("native-" + group)
    readme = (folder/"README.md").read_text()
    require(readme.strip(), "empty README")
    for name in SCRIPTS[group]:
        script = folder/"scripts"/name
        require("SPDX-License-Identifier: MIT" in script.read_text(), "missing MIT tag " + name)
        subprocess.run(["/bin/bash", "-n", script], check=True, timeout=5)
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


def main():
    modules = {}
    for group in SCRIPTS:
        check = step(PYTHON + [__file__, group], 20)
        modules[group] = json.loads(check["output"]) if check["status"] == "passed" else check
    checks = {}
    for name, args, limit in (
        ("tests", ["-m", "unittest", "discover", "-s", str(HERE)], 45),
        ("four_ssdt", [HERE/"acpi/verify_minimal_set.py"], 45),
        ("usb_stack", [HERE/"usb_manifest/verify_stack_bundle.py"], 90),
        ("oc_patch_plan", [HERE/"usb_manifest/oc_patch_plan.py"], 90),
    ):
        result = step(PYTHON + args, limit)
        result.pop("output", None)
        checks[name] = result
    # Default packages remain mandatory. Audit any separately assembled review tree too.
    for tier in (1, 2, 3):
        path = Path(f"/tmp/native-tier{tier}-usb-stage")
        if os.path.lexists(path):
            try:
                digest = complete_manifest(directory(path))
                plan, sums = review(path, tier)
                checks[f"tier{tier}"] = dict(status="passed", files=len(sums), manifest_sha256=digest,
                    drivers=list(plan["kernel_enable"]), live_boot_verified=False)
            except (OSError, ValueError, KeyError, TypeError, AttributeError) as exc:
                checks[f"tier{tier}"] = dict(status="failed", error=str(exc))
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
                  utc=datetime.now(timezone.utc).isoformat(), modules=modules, checks=checks)
    path = BASE/"FULL_NATIVE_STATUS.json"
    publish(path, json.dumps(report, indent=2, ensure_ascii=False) + "\n")
    for group, result in modules.items():
        package = result.get("stage", {})
        print(group, result.get("license", result.get("error")), package.get("status"),
              package.get("error", package.get("hint", "")))
    print(status, path)
    return int(status != "passed")


if __name__ == "__main__":
    if len(sys.argv) == 2:
        print(json.dumps(module(sys.argv[1])))
    else:
        sys.exit(main())
