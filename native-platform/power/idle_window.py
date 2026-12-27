# SPDX-License-Identifier: MIT
"""Measure an observed window without requesting idle, sleep or privileged probes."""
import argparse
from datetime import datetime, timezone
import json
import math
from pathlib import Path
import platform
import re
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from acceptance.baseline import validate
from acceptance.collect_baseline import Probe
from acceptance.compare_baselines import window
from power.power_audit import delta
from scripts.output import BASE, private, publish


def endpoint(probe):
    snapshot = probe.snapshot()
    assertions = probe.run("pmset", "-g", "assertions")
    counts = dict((key, int(v)) for key, v in re.findall(
        r"^\s*(\w+)\s+(\d+)\s*$", assertions.partition("Listed by owning process")[0], re.M))
    diag = probe.run("sysctl", "-n", "debug.flmhpm.idle_diag")
    cores = {cpu: dict(cc6=int(a), cc7=int(b), age_ms=int(age))
             for cpu, a, b, age in re.findall(r"\bc(\d+):(\d+)/(\d+)@(\d+)ms", diag)}
    frequency = probe.run("sysctl", "-n", "hw.cpufrequency")
    return snapshot, dict(assertions=counts, assertion_detail=assertions, cores=cores,
                          reported_cpu_hz=int(frequency) if frequency.isdigit() else None,
                          thermal=probe.run("pmset", "-g", "therm"),
                          sensors=json.loads(snapshot["raw"] or "{}").get("power_cstate", {}))


def differences(data, first, last):
    a, b = data["start"], data["end"]
    if not a["boot"] or a["boot"] != b["boot"]:
        return None
    cores = {}
    for cpu in sorted(first["cores"].keys() | last["cores"].keys(), key=int):
        x, y = first["cores"].get(cpu, {}), last["cores"].get(cpu, {})
        cores[cpu] = {k: y[k]-x[k] if k in x and k in y and y[k] >= x[k] else None
                      for k in ("cc6", "cc7")}
    display = window(data)
    display["ratio_valid"] = "miss_fraction" in display
    return dict(package_ticks=delta(a, b), core_ticks=cores, display=display,
                assertions={k: last["assertions"][k]-v for k, v in first["assertions"].items()
                            if k in last["assertions"]})


def sample(seconds):
    probe = Probe()
    env = dict(date=datetime.now(timezone.utc).isoformat(), model=probe.run("sysctl", "-n", "hw.model"),
               arch=platform.machine(), macos=probe.run("sw_vers", "-productVersion"),
               build=probe.run("sw_vers", "-buildVersion"), workload="idle requested, load unverified",
               power=probe.run("pmset", "-g", "batt").partition("\n")[0])
    policy = probe.run("pmset", "-g")
    t0 = time.monotonic()
    a, first = endpoint(probe)
    samples = []
    while True:
        now = time.monotonic()
        if samples and now >= t0 + seconds:
            break
        raw = probe.run("sysctl", "-n", "debug.flmhpm.smc")
        match = re.search(r"\bp_pkg=(\d+)mW p_pkg_state=valid p_pkg_age_ms=(\d+)", raw)
        if match:
            samples.append(dict(offset_s=now-t0, mw=int(match[1]), age_ms=int(match[2])))
        if now >= t0 + seconds:
            break
        time.sleep(max(0, min(now+1, t0+seconds)-time.monotonic()))
    env["duration_s"] = time.monotonic()-t0
    b, last = endpoint(probe)
    data = dict(schema_version=1, environment=env, errors=probe.errors, start=a, end=b,
                identity=dict(git_sha=probe.run("git", "-C", str(probe.root), "rev-parse", "HEAD"),
                              worktree_status=None, kexts=None),
                displays=None, audio=None, default_hal=None, network=dict(interfaces=None, wifi_tx_mbps=None),
                power=dict(policy=policy, assertions=last["assertions"] or None))
    diff = differences(data, first, last)
    if diff is None:
        probe.errors.append("unverified boot window")
    required = ("pkg_temp_c", "fan0_rpm", "fan1_rpm", "p_pkg_mw", "p_ia_mw", "p_gt_mw")
    if (not samples or any(not e["cores"] or not e["assertions"] or not e["reported_cpu_hz"]
                           or any(e["sensors"].get(k) is None for k in required) for e in (first, last))
            or (diff and (None in diff["package_ticks"].values()
                          or not {"vbl_checked", "vbl_miss"} <= diff["display"].keys()))):
        probe.errors.append("incomplete telemetry")
    validate(data)
    return data, dict(requested_s=seconds, elapsed_s=env["duration_s"], start=first, end=last,
                      delta=diff, package_samples=samples, errors=probe.errors,
                      sampled_mean_mw=sum(s["mw"] for s in samples)/len(samples) if samples else None)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--seconds", type=float, default=5)
    parser.add_argument("--run-dir", type=Path, default=BASE)
    args = parser.parse_args()
    if not math.isfinite(args.seconds) or args.seconds <= 0:
        parser.error("expected positive finite seconds")
    if args.run_dir != BASE and (args.run_dir.parent != BASE or not args.run_dir.name.startswith("run.")):
        parser.error("expected private audit run directory")
    private()
    out = private(args.run_dir)
    data, report = sample(args.seconds)
    for name, obj in (("idle_window", data), ("idle_delta", report)):
        publish(out / (name+".json"), json.dumps(obj, indent=2)+"\n")
    print(out / "idle_delta.json")
    sys.exit(int(bool(data["errors"])))
