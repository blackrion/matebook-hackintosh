"""Portable, read-only Mac probes. A portable report never signs off the system."""
import argparse
import datetime
import hashlib
import json
import math
from pathlib import Path
import platform
import re
import statistics
import subprocess
import sys
import tempfile
import time
import uuid

from probe_manifest import BASELINE, compile_command, product, source_path, visible_120hz, complete_gpu, complete_audio

PROTOCOL = "mac-probes/v1"
KINDS = ("grok-vm", "vm", "matebook", "apple-physical", "unknown")
FILES = {key: source_path(key).name for key in BASELINE}
SOURCE_PATHS = {path.name: path for path in map(source_path, (*BASELINE, "context"))}
SOURCE_PATHS["common.h"] = source_path("context").with_name("common.h")
SOURCE_PATHS["display_visibility.h"] = source_path("context").with_name("display_visibility.h")
# The public schema is fixed. Do not infer direction or units from the imported file.
METRICS = {
    "ipc": {"pipe_rtt_p99_us": "us"},
    "memory": {k + "_GBs": "GB/s" for k in ("read", "write", "copy", "triad")},
    "gpu": {"vec4_GBs": "GB/s", "glass9_Gpix_s": "Gpixel/s", "surface_roundtrip_us": "us"},
    "pixel": {"passed": "count"},
    "audio": {"jitter_p99_us": "us", "overloads": "count", "late": "count"},
    "video": {"encode_fps": "fps", "decode_fps": "fps", "first_frame_ms": "ms"},
    "drag": {"p99_ms": "ms", "drag_stutters": "count"},
}
METRICS["video_metal"] = dict(METRICS["video"], metal_init_ms="ms", startup_to_first_frame_ms="ms")
EMBEDDED = None


def sources():
    if EMBEDDED is not None:
        return EMBEDDED
    tools = Path(__file__).resolve().parents[1]
    return {name: (tools / path).read_text() for name, path in SOURCE_PATHS.items()}


def pack():
    # Produce a human-readable, standalone script, with no local data or binary blobs.
    if EMBEDDED is not None:
        raise ValueError("already packaged")
    script = Path(__file__).read_text()
    manifest = Path(__file__).with_name("probe_manifest.py").read_text()
    script = re.sub(r"^from probe_manifest import .*", lambda _: manifest, script, count=1, flags=re.M)
    print(script.replace("EMBEDDED = None", "EMBEDDED = " + repr(sources()), 1), end="")


def query(*args):
    try:
        return subprocess.check_output(args, text=True, stderr=subprocess.DEVNULL, timeout=6).strip() or None
    except (OSError, subprocess.SubprocessError):
        return None


def compile_probe(root, filename):
    src = root / filename
    binary = root / product(src)
    cp = subprocess.run(compile_command(src, binary), cwd=root, capture_output=True,
                        timeout=60, text=True)
    if cp.returncode:
        print(cp.stderr[-1200:], file=sys.stderr)
        raise ValueError(f"compile failed: {filename}")
    return binary


def identity(root, kind):
    model = query("sysctl", "-n", "hw.model")
    hv = query("sysctl", "-n", "kern.hv_vmm_present")
    if kind not in ("vm", "grok-vm") and (hv == "1" or "virtual" in (model or "").lower()):
        kind = "vm"
    if kind == "apple-physical" and (hv != "0" or query("sysctl", "-n", "debug.intelxe.surfvram")):
        kind = "unknown"
    host = dict(kind=kind, build=query("sw_vers", "-buildVersion"), model=model, hypervisor=hv,
                arch=platform.machine(), sdk=query("xcrun", "--show-sdk-version"),
                cores=query("sysctl", "-n", "hw.logicalcpu"))
    try:
        host.update(json.loads(query(compile_probe(root, source_path("context").name)) or "{}"))
    except (ValueError, OSError, subprocess.SubprocessError) as exc:
        host["context_error"] = str(exc)
    return host


def power():
    source = (query("pmset", "-g", "batt") or "").split("\n")[0]
    return "ac" if "AC Power" in source else "battery" if "Battery Power" in source else None


def observe(seconds):
    """Measure an operator-selected interval without requesting a sleep or changing policy."""
    # This local-only command is not included in the standalone VM CLI.
    from smc_snapshot import fresh_snapshot, smc_domains

    def snapshot():
        stats = query("pmset", "-g", "stats") or ""
        counts = {k: int(v) for k, v in re.findall(
            r"^(Sleep Count|Dark Wake Count|User Wake Count):\s*(\d+)", stats, re.M)}
        return dict(utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
                    power=power(), wake_counts=counts)

    _, warmup = fresh_snapshot(("p_pkg",))
    before = snapshot()
    began = time.monotonic()
    samples = []
    last_update = None
    for i in range(seconds):
        remaining = began + i - time.monotonic()
        if remaining > 0:
            time.sleep(remaining)
        raw, refresh = fresh_snapshot(("p_pkg",), budget=max(0, began+i+1-time.monotonic()))
        elapsed = time.monotonic()-began
        row = smc_domains({"flmhpm.smc": raw})["p_pkg"]
        valid = row["status"] == "valid" and row["value"] > 0
        # A recently cached reading may recur. Count each RAPL update only once.
        update = elapsed - row["age_ms"]/1000 if valid else None
        repeated = valid and last_update is not None and update-last_update < .05
        if valid and not repeated:
            last_update = update
        samples.append(dict(offset=i, elapsed_s=round(elapsed, 4), repeated=repeated,
                            package_mw=row["value"] if valid else None, reads=refresh["reads"],
                            reported_state=row["state"], age_ms=row["age_ms"]))
    after = snapshot()
    start, end = before["wake_counts"], after["wake_counts"]
    delta = {k: end[k]-start[k] for k in start if k in end and end[k] >= start[k]}
    readings = [s["package_mw"] for s in samples if not s["repeated"]]
    return dict(before=before, after=after, warmup=warmup, wake_delta=delta, package_samples=samples,
                distinct_readings=sum(x is not None for x in readings),
                median_package_mw=statistics.median(readings) if readings and None not in readings else None,
                scope="package telemetry only, no whole-system wattage or sleep quality claim", signoff=False)


def args_for(name, quick):
    if name == "ipc":
        return ["--ipc"]
    if name == "video_metal":
        return ["--metal-first", "--json"]
    return ["--json"] + (["--quick"] if quick and name != "video" else [])


def collect(args):
    files = sources()
    names = args.probes or ["ipc", "memory", "pixel", "gpu", "video", "video_metal"]
    if len(set(names)) != len(names):
        raise ValueError("duplicate probe")
    if "drag" in names and not args.gui:
        raise ValueError("drag requires --gui")
    if "drag" not in names and args.gui:
        names = [*names, "drag"]
    version = hashlib.sha256(json.dumps(files, sort_keys=True).encode()).hexdigest()
    with tempfile.TemporaryDirectory(prefix="mac-probes-") as tmp:
        root = Path(tmp)
        for name, source in files.items():
            path = root / SOURCE_PATHS[name]
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(source)
        host = identity(root / source_path("context").parent, args.kind)
        builds, errors, compiled = {}, {}, {}
        for key in names:
            if key in ("gpu", "pixel") and "metal" in host and not host["metal"]:
                errors[key] = "no Metal device"
                continue
            try:
                filename = FILES[key]
                if filename not in compiled:
                    compiled[filename] = compile_probe(root / source_path(key).parent, filename)
                builds[key] = compiled[filename]
            except (ValueError, OSError, subprocess.SubprocessError) as exc:
                errors[key] = str(exc)
        runs = []
        for _ in range(args.rounds):
            run = dict(run_id=str(uuid.uuid4()), utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
                       power=power(), samples={})
            for name in names:
                if name in errors:
                    run["samples"][name] = dict(error=errors[name])
                    continue
                try:
                    cp = subprocess.run([builds[name], *args_for(name, args.quick)], cwd=root, text=True,
                                        capture_output=True, timeout=55)
                    row = dict(rc=cp.returncode, raw=json.loads(cp.stdout) if cp.stdout.strip() else {})
                except (ValueError, OSError, subprocess.SubprocessError) as exc:
                    row = dict(error=str(exc))
                run["samples"][name] = row
            run["end_power"] = power()
            runs.append(run)
        return dict(protocol=PROTOCOL, workload=version, host=host, quick=args.quick, runs=runs, signoff=False)


def numbers(values):
    return all(type(v) in (int, float) and 0 < v < 10**12 for v in values)


def extract(name, row, quick):
    if not isinstance(row, dict):
        raise ValueError("malformed sample")
    data = row.get("raw")
    if not isinstance(data, dict) or type(row.get("rc")) is not int:
        raise ValueError(row.get("error") or "no probe output")
    if data.get("status") == "unverified":
        raise ValueError(str(data.get("reason", "unavailable")) + " " + str(data.get("osstatus", "")))
    if data.get("synthetic", False) is not False or data.get("status") not in (None, "observed"):
        raise ValueError("not a live sample")
    if row["rc"] != 0 and not (name == "pixel" and row["rc"] == 1 and data.get("failed")):
        raise ValueError("probe exit " + str(row["rc"]))
    if name == "ipc":
        times = data.get("rtt_ns")
        if not isinstance(times, list) or len(times) != 3000 or not numbers(times):
            raise ValueError("incomplete IPC samples")
        data = dict(pipe_rtt_p99_us=sorted(times)[2969] / 1000)
    elif name == "drag":
        dt = data.get("interval_ms")
        if (not isinstance(dt, list) or not dt or not numbers(dt) or sum(dt) < (3000 if quick else 30000)
                or data.get("clock") != "CADisplayLink" or data.get("target_hz") != 120):
            raise ValueError("incomplete CADisplayLink window")
        if not visible_120hz(data, len(dt), 2):
            raise ValueError("missing visible 120 Hz window on an awake, unlocked display")
        data = dict(p99_ms=sorted(dt)[math.ceil(len(dt)*.99)-1], drag_stutters=sum(x > 10.42 for x in dt))
    elif name == "memory" and data.get("MiB_per_array") != (16 if quick else 128):
        raise ValueError("wrong memory load")
    elif name == "pixel":
        failed = data.get("failed")
        if not isinstance(failed, list) or data.get("passed") != 21-len(failed) or bool(failed) != bool(row["rc"]):
            raise ValueError("inconsistent pixel count")
    elif name == "audio" and not complete_audio(data, 2 if quick else 10):
        raise ValueError("incomplete live audio interval")
    elif name == "gpu" and not complete_gpu(data, quick):
        raise ValueError("incomplete GPU output verification")
    elif name in ("video", "video_metal"):
        if (data.get("hardware_encode") is not True or data.get("hardware_decode") is not True
                or data.get("frames") != 24 or data.get("status") != "observed"):
            raise ValueError("unconfirmed hardware video path")
        # Pre-bootstrap v1 artifacts only exercised direct VT.
        expected = "direct" if name == "video" else "metal-first"
        if data.get("bootstrap", "direct") != expected:
            raise ValueError("different video initialization path")
        if "bootstrap" in data:
            init = data.get("metal_init_ms")
            startup, first = data.get("startup_to_first_frame_ms"), data.get("first_frame_ms")
            if (name == "video_metal" and (not numbers([init]) or not data.get("metal_device"))
                    or name == "video" and (type(init) not in (float, int) or init != 0)
                    or not numbers([startup, first]) or startup < init + first):
                raise ValueError("invalid startup timing")
    result = {}
    for key, unit in METRICS[name].items():
        value = data.get(key)
        if unit == "count":
            valid = type(value) is int and 0 <= value < 10**12
        else:
            valid = numbers([value]) or (key == "jitter_p99_us" and type(value) in (float, int) and value == 0)
        if not valid:
            raise ValueError("invalid " + key)
        result[key] = value
    return result


def report(doc):
    if not isinstance(doc, dict) or doc.get("protocol") != PROTOCOL or type(doc.get("quick")) is not bool:
        raise ValueError("invalid baseline protocol")
    host, runs = doc.get("host"), doc.get("runs")
    if not isinstance(host, dict) or host.get("kind") not in KINDS or not isinstance(runs, list) or not 1 <= len(runs) <= 9:
        raise ValueError("invalid host or rounds")
    if host["kind"] in ("apple-physical", "matebook") and (
            host.get("hypervisor") not in ("0", None) or "virtual" in str(host.get("model")).lower()
            or "paravirtual" in str(host.get("metal")).lower()):
        raise ValueError("conflicting virtualization evidence")
    ids, names, powers = set(), set(), set()
    for run in runs:
        if not isinstance(run, dict) or not isinstance(run.get("samples"), dict) or not run["samples"]:
            raise ValueError("empty run")
        run_id = run.get("run_id")
        if not isinstance(run_id, str) or not run_id.strip() or run_id.strip() in ids:
            raise ValueError("missing or duplicate run_id")
        ids.add(run_id.strip())
        names.update(run["samples"])
        for field in ("power", "end_power"):
            if run.get(field) not in (None, "ac", "battery"):
                raise ValueError("invalid power state")
            powers.add(run.get(field))
    if not names <= FILES.keys() or not re.fullmatch("[a-f0-9]{64}", str(doc.get("workload"))):
        raise ValueError("unknown probe or missing workload")
    result = {}
    for name in sorted(names):
        try:
            series = [extract(name, run["samples"].get(name), doc["quick"]) for run in runs]
            metrics = {}
            for key, unit in METRICS[name].items():
                values = [sample[key] for sample in series]
                metrics[key] = dict(unit=unit, samples=values, median=statistics.median(values))
            failed = (name == "pixel" and any(r["passed"] != 21 for r in series)
                      or name == "audio" and any(r["overloads"] or r["late"] for r in series))
            result[name] = dict(status="FAIL" if failed else "PASS", metrics=metrics)
            if name == "drag":
                result[name]["endpoint"] = "CADisplayLink callbacks, not scanout or per-window frames"
            if name in ("video", "video_metal"):
                result[name]["bootstrap"] = "direct" if name == "video" else "metal-first"
                startup = [r["samples"][name]["raw"].get("startup_to_first_frame_ms") for r in runs]
                if numbers(startup):
                    metrics["startup_to_first_frame_ms"] = dict(unit="ms", samples=startup,
                                                                 median=statistics.median(startup))
            if name == "audio":
                formats = {(r["samples"][name]["raw"]["frames"], r["samples"][name]["raw"]["sample_rate"]) for r in runs}
                result[name]["format"] = list(formats.pop()) if len(formats) == 1 else None
        except ValueError as exc:
            result[name] = dict(status="UNVERIFIED", reason=str(exc))
    return dict(host=host, protocol=PROTOCOL, workload=doc["workload"], quick=doc["quick"], rounds=len(runs),
                power=powers.pop() if len(powers) == 1 else None, probes=result, signoff=False)


def compare(reference, candidate):
    a, b = report(reference), report(candidate)
    result = {}
    same_runs = {r["run_id"].strip() for r in reference["runs"]} & {r["run_id"].strip() for r in candidate["runs"]}
    hosts = [a["host"], b["host"]]
    for name in sorted(a["probes"].keys() | b["probes"].keys()):
        x, y = (v["probes"].get(name, {}) for v in (a, b))
        reason = None
        if not x.get("metrics") or not y.get("metrics"):
            result[name] = dict(status="UNVERIFIED", reason="missing complete samples")
            continue
        if same_runs:
            reason = "overlapping run IDs"
        elif (a["workload"] != b["workload"] or a["quick"] != b["quick"]
              or x["metrics"].keys() != y["metrics"].keys()):
            reason = "workload mismatch"
        elif name != "pixel":
            kinds = {h["kind"] for h in hosts}
            if "unknown" in kinds or (kinds & {"vm", "grok-vm"} and len(kinds) != 1):
                reason = "virtual or unknown environment cannot stand in for hardware"
            elif any(h["kind"] in ("apple-physical", "matebook") and h.get("hypervisor") != "0" for h in hosts):
                reason = "incomplete physical host identity"
            elif any(not h.get("model") or not h.get("arch") or type(h.get("low_power")) is not bool
                     or h.get("thermal") not in (0, 1, 2, 3) for h in hosts):
                reason = "incomplete environment"
            elif any(hosts[0][k] != hosts[1][k] for k in ("low_power", "thermal")):
                reason = "thermal or low power state mismatch"
            elif len(kinds) == 1 and hosts[0] != hosts[1]:
                reason = "environment changed"
            elif min(a["rounds"], b["rounds"]) < 3 or a["quick"]:
                reason = "requires three full runs"
            elif not a["power"] or a["power"] != b["power"]:
                reason = "power state unknown or different"
            elif not hosts[0].get("build") or hosts[0]["build"] != hosts[1].get("build"):
                reason = "OS build mismatch"
            elif name == "audio" and (not x.get("format") or x["format"] != y.get("format")):
                reason = "audio format mismatch"
            elif name == "drag" and (any(not h.get("resolution") or h.get("hz") != 120 for h in hosts)
                                     or hosts[0]["resolution"] != hosts[1]["resolution"]):
                reason = "display mode not matched at 120 Hz"
        if reason:
            result[name] = dict(status="INCOMPARABLE", reason=reason)
        else:
            delta = {k: dict(unit=v["unit"], candidate_minus_reference=y["metrics"][k]["median"]-v["median"])
                     for k, v in x["metrics"].items()}
            result[name] = dict(status="FAIL" if "FAIL" in (x["status"], y["status"]) else "PASS", delta=delta)
    return dict(probes=result, reference=a, candidate=b, signoff=False)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    subs = parser.add_subparsers(dest="action", required=True)
    if EMBEDDED is None:
        subs.add_parser("pack", help="emit standalone Grok VM collector source on stdout")
        obs = subs.add_parser("observe", help="sample package power and sleep/wake counters without changing policy")
        obs.add_argument("--seconds", type=int, default=10, metavar="N")
    c = subs.add_parser("collect")
    c.add_argument("--kind", choices=("grok-vm",) if EMBEDDED is not None else KINDS,
                   default="grok-vm" if EMBEDDED is not None else "matebook")
    c.add_argument("--probes", nargs="+", choices=list(FILES))
    c.add_argument("--rounds", type=int, choices=range(1, 10), default=3)
    c.add_argument("--quick", action="store_true")
    c.add_argument("--gui", action="store_true", help="include visible window drag")
    subs.add_parser("report").add_argument("path", type=Path)
    cmp = subs.add_parser("compare")
    cmp.add_argument("reference", type=Path)
    cmp.add_argument("candidate", type=Path)
    args = parser.parse_args()
    try:
        if args.action == "pack":
            pack()
            return 0
        if args.action == "observe":
            if not 1 <= args.seconds <= 3600:
                raise ValueError("seconds must be 1..3600")
            observation = observe(args.seconds)
            print(json.dumps(observation, indent=2))
            return 0 if observation["median_package_mw"] is not None else 2
        if args.action == "collect":
            result = collect(args)
            summary = report(result)
        elif args.action == "report":
            result = summary = report(json.loads(args.path.read_text()))
        else:
            result = summary = compare(json.loads(args.reference.read_text()), json.loads(args.candidate.read_text()))
        print(json.dumps(result, allow_nan=False, ensure_ascii=False, indent=None if args.action == "collect" else 2))
        states = [row["status"] for row in summary["probes"].values()]
        return 1 if "FAIL" in states else 2 if any(s != "PASS" for s in states) else 0
    except (ValueError, TypeError, KeyError, OSError, OverflowError) as exc:
        print(json.dumps(dict(error=str(exc), signoff=False, status="INCOMPARABLE")))
        return 2


if __name__ == "__main__":
    sys.exit(main())
