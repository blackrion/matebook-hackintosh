"""Measure CoreAudio and Intel placement with and without background pressure."""
import argparse
import ctypes
from contextlib import contextmanager
import hashlib
import json
import math
import os
from pathlib import Path
import random
import signal
import subprocess
import sys
import tempfile
import time

from system_cts_probe import build, collect, uncached

METRICS = ("jitter_p99_us", "late", "overloads", "ui_p_ratio", "bg_p_ratio", "ipc_p99_us")


def judge(baseline, loaded):
    for row in (baseline, loaded):
        if not isinstance(row, dict) or any(
            type(row.get(k)) not in (int, float) or not 0 <= row[k] < math.inf for k in METRICS
        ) or any(type(row[k]) is not int for k in ("late", "overloads")) or any(
            row[k] > 1 for k in ("ui_p_ratio", "bg_p_ratio")
        ):
            return dict(evidence_mode="unverified", reason="missing or invalid metrics")
    score = loaded["ui_p_ratio"] - .2*loaded["bg_p_ratio"]
    checks = dict(overloads=loaded["overloads"] == 0, late=loaded["late"] == 0,
                  ipc=loaded["ipc_p99_us"] <= 1000, placement=score >= .95)
    return dict(evidence_mode="observed_auto" if all(checks.values()) else "failed",
                checks=checks, score=score, baseline=baseline, loaded=loaded,
                delta={k: loaded[k]-baseline[k] for k in METRICS})


# Darwin sys/resource.h. Python exposes setpriority but omits these selectors.
PRIO_DARWIN_PROCESS = 4
PRIO_DARWIN_BG = 0x1000


def worker(path, ready, policy):
    if policy == "darwin-bg":
        os.setpriority(PRIO_DARWIN_PROCESS, 0, PRIO_DARWIN_BG)
    elif policy == "nice":
        os.nice(10)
    else:
        raise ValueError("unknown pressure policy")
    background = os.getpriority(PRIO_DARWIN_PROCESS, 0)
    if background != int(policy == "darwin-bg"):
        raise OSError("unexpected Darwin background state")
    report = dict(kind="disk" if path else "cpu", darwin_bg=background,
                  nice=os.getpriority(os.PRIO_PROCESS, 0),
                  qos_class_self=ctypes.CDLL(None).qos_class_self())

    def publish():
        pending = Path(ready).with_suffix(".tmp")
        pending.write_text(json.dumps(report))
        pending.replace(ready)

    deadline = time.monotonic() + 60
    if path:
        with open(path, "rb", buffering=0) as f:
            uncached(f.fileno())
            pages = os.fstat(f.fileno()).st_size // 4096
            while time.monotonic() < deadline:
                if len(os.pread(f.fileno(), 4096, 4096*random.randrange(pages))) != 4096:
                    raise OSError("short pressure read")
                if ready:
                    publish()
                    ready = None
    else:
        data = os.urandom(65536)
        while time.monotonic() < deadline:
            hashlib.sha256(data).digest()
            if ready:
                publish()
                ready = None


def stop(children):
    for child in children:
        if child.poll() is None:
            child.terminate()
    for child in children:
        try:
            child.wait(timeout=1)
        except subprocess.TimeoutExpired:
            child.kill()
            child.wait()


@contextmanager
def pressure(tmp, cpus, policy="darwin-bg"):
    path = Path(tmp)/"pressure"
    children = []
    try:
        with path.open("wb") as f:
            for _ in range(16):
                f.write(os.urandom(1024*1024))
            f.flush()
            os.fsync(f.fileno())
        markers = [Path(tmp)/f"ready{i}" for i in range(cpus+1)]
        for i, marker in enumerate(markers):
            marker.unlink(missing_ok=True)
            children.append(subprocess.Popen(
                [sys.executable, "-B", "-c", "from mixed_criticality_bench import worker; "
                 "import sys; worker(*sys.argv[1:])", path if i == 0 else "", marker, policy],
                cwd=Path(__file__).resolve().parent))
        deadline = time.monotonic()+10
        while not all(p.exists() for p in markers):
            if any(p.poll() is not None for p in children) or time.monotonic() > deadline:
                raise OSError("pressure worker startup failed")
            time.sleep(.01)
        yield [json.loads(p.read_text()) for p in markers]
        if any(p.poll() is not None for p in children):
            raise OSError("pressure ended before sampling finished")
    finally:
        stop(children)


def sample(audio, placement, quick):
    children = []
    try:
        for cmd in ([audio, "--json", *(["--quick"] if quick else [])],
                    [placement, "12000" if quick else "50000"]):
            children.append(subprocess.Popen(cmd, stdout=subprocess.PIPE, text=True))
        # Drain the large RTT array first so a full pipe cannot stall placement.
        results = []
        for child in reversed(children):
            out, _ = child.communicate(timeout=25)
            if child.returncode == 3:
                raise NotImplementedError("Intel P/E placement unavailable")
            if child.returncode:
                raise OSError(f"{child.args[0].name} exited {child.returncode}")
            results.append(json.loads(out))
        p, a = results
    finally:
        stop(children)
        for child in children:
            child.stdout.close()
    return summarize(p, a)


def summarize(p, a):
    n = p["samples_each"]
    if (a["synthetic"] is not False or a["cycles"] <= 0 or n <= 0 or len(p["rtt_ns"]) != n
            or any(type(t) is not int or t < 0 for t in p["rtt_ns"])):
        raise ValueError("invalid audio or placement samples")
    diagnostics = {k: p[k] for k in ("ui_qos", "bg_qos", "utility_qos") if k in p}
    if "utility_p" in p:
        diagnostics["util_p_ratio"] = p["utility_p"]/n
    return dict(**diagnostics, jitter_p99_us=a["jitter_p99_us"], late=a["late"], overloads=a["overloads"],
                cycles=a["cycles"], samples_each=n, ui_p_ratio=p["ui_p"]/n, bg_p_ratio=p["bg_p"]/n,
                ipc_p99_us=sorted(p["rtt_ns"])[math.ceil(.99*n)-1]/1000)


def bench(quick, policy="darwin-bg"):
    with tempfile.TemporaryDirectory() as tmp:
        audio, placement = build("audio", tmp), build("ipc", tmp)
        cpus = max(2, (os.cpu_count() or 4)//2)
        base = sample(audio, placement, quick)
        with pressure(tmp, cpus, policy) as workers:
            loaded = sample(audio, placement, quick)
        return dict(cpu_workers=cpus, disk_workers=1, pressure_policy=policy,
                    pressure_workers=workers, **judge(base, loaded))


def interrupt(signum, frame):
    raise KeyboardInterrupt


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--quick", action="store_true")
    parser.add_argument("--json", action="store_true")
    parser.add_argument("--pressure-policy", choices=("darwin-bg", "nice"), default="darwin-bg",
                        help="Darwin process backgrounding (default) or nice(+10) control")
    args = parser.parse_args()
    signal.signal(signal.SIGTERM, interrupt)
    signal.signal(signal.SIGHUP, interrupt)
    result = collect(lambda: bench(args.quick, args.pressure_policy))
    print(json.dumps(dict(mixed_criticality=result), indent=None if args.json else 2))
    sys.exit(int(result["evidence_mode"] != "observed_auto"))
