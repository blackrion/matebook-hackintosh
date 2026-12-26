"""Read-only live checks. All generated artifacts stay in a private /tmp directory."""
import argparse
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
import json
import math
import os
from pathlib import Path
import re
import subprocess as sp
import sys
import tempfile
import time
import xml.etree.ElementTree as ET

HERE = Path(__file__).resolve().parent
TOOLS = HERE.parent
if str(TOOLS) not in sys.path:
    sys.path.insert(0, str(TOOLS))

import probe_manifest as probes
import system_cts_probe as cts
from hacktion_lib.status import collect_telemetry
from hardware_snapshot import summary_lines
from smc_snapshot import fresh_snapshot, smc_domains
from sysutil import parse_sysctl_batch_output

STATUS = ("PASS", "WARN", "UNVERIFIED", "FAIL")
NAMES = ("急滚与 Animation Hitches", "内核增量", "Metal 与 UMA 本机基线",
         "进程加载与 Sandbox", "显示与背光", "调度与 SMC", "音频、触控与 EC", "漂移与睡眠")
KEYS = ("nmxaccel_present_deadline", "intelxe.wait_segments", "intelxe.uma_copy_lat",
        "intelxefb_phase_stats", "intelxefb_frame_trace_summary", "intelxefb_tile4_stats",
        "nmxaccel_present_us", "nmxaccel_mark_timeouts", "nmxaccel_flip_late")
PROBES = tuple(probes.product(probes.source_path(key)) for key in probes.GATE)


def verdict(ok):
    return "UNVERIFIED" if ok is None else "PASS" if ok else "FAIL"


def grade(value, limit=5):
    return verdict(value <= limit if value is not None else None)


def worst(states):
    return max(states, key=STATUS.index, default="UNVERIFIED")


def summary(intervals):
    values = sorted(intervals)
    missed = sum(max(0, math.floor(ms * .12 + .5) - 1) for ms in values)
    return dict(n=len(values), missed=missed, hitch_ms_s=1000 * missed / .12 / sum(values),
                **{f"p{p}_ms" if p < 100 else "max_ms": values[math.ceil(p*len(values)/100)-1]
                   for p in (50, 95, 99, 100)})


def client(data):
    frames = sorted(data["frames"])
    if len(frames) != data["submitted"] or data["scale"] < 2:
        raise ValueError("missing callbacks or non-Retina display")
    first, steady = [], []
    for r in range(6):
        rows = [row for row in frames if row[0] == r]
        start = previous = rows[0][2]
        intervals = []
        for i, (_, index, origin, stamp) in enumerate(rows):
            if index != i or origin != start or not math.isfinite(stamp):
                raise ValueError("invalid callback")
            if stamp == 0:  # discarded drawable, elapsed time remains in next interval
                continue
            if stamp <= previous:
                raise ValueError("non-monotonic presentedTime")
            intervals.append((stamp-previous)*1000)
            previous = stamp
        if len(intervals) < 4 or previous-start < 1.98:
            raise ValueError("incomplete burst")
        first.extend(intervals[:3])
        steady.extend(intervals[3:])
    return dict(scale=data["scale"], discarded=len(frames)-len(first)-len(steady),
                first=summary(first), steady=summary(steady), all=summary(first+steady))


def numbers(raw):
    return {k: int(v) for k, v in re.findall(r'\b(\w+)=(\d+)(?=\s|$)', raw)}


def counters(raw):
    out = {}
    for key in KEYS:
        value = raw.get(key, "")
        if key in ("nmxaccel_mark_timeouts", "nmxaccel_flip_late"):
            if value.isdecimal():
                out[key[9:]] = int(value)
        elif key == "nmxaccel_present_us":
            for name, n in re.findall(r'(\w+) n (\d+) avg', value):
                out["present_us."+name] = int(n)
        elif key == "nmxaccel_present_deadline":
            for line in value.splitlines():
                prefix = line.split(" ")[0]
                for k, n in numbers(line).items():
                    out[(prefix+"." if prefix in ("first", "steady") else "")+k] = n
        elif key in KEYS[1:4]:
            for line in value.splitlines():
                if "bins=" not in line:
                    out.update(numbers(line))
                    continue
                if not value.startswith("us <=32,64,128,256,512,1000,2000,4000,8333,16667,over\n"):
                    continue
                m = re.fullmatch(r'(\S+) bins=([\d,]+) n=(\d+) max_us=\d+', line)
                if m:
                    bins = list(map(int, m[2].split(",")))
                    if len(bins) == 11 and sum(bins) == int(m[3]):
                        out[m[1]] = sum(bins)
                        out[m[1]+".gt8333"] = sum(bins[9:])
                        if m[1] == "vbl.irq_to_thread":
                            out[m[1]+".gt2000"] = sum(bins[7:])
        else:
            out.update({k: v for k, v in numbers(value).items() if k in
                        ("epoch", "scan_n", "scan_dhw1", "flip_n", "flip_dhw1", "flip_dhw2",
                         "flip_dhw_gt2", "tile4_n", "dpt_n", "underruns", "plane_faults")})
    return out


def kernel(before, after):
    a, b = map(counters, (before, after))
    if "epoch" not in a or a["epoch"] != b.get("epoch"):
        raise ValueError("FrameTrace epoch missing/reset")
    d = {k: b[k]-a[k] for k in a.keys() & b.keys() if b[k] >= a[k]}
    zero = ["version_fallback", "mark_timeouts", "sync.client_reacquire.gt8333",
            "unlocked", "no_period", "flip_late", "underruns", "plane_faults"]
    info = ["dirty_family_trylock_busy", "over_2_periods", "vbl.irq_to_thread.gt2000",
            "sync.call.gt8333", "sync.timeout_race", "sync.fallback"]
    for kind in ("linear", "tile4"):
        for mode in ("normal", "scanout"):
            zero.append(f"{kind}.{mode}.vmMap.gt8333")
            info.append(f"{kind}.{mode}.total.gt8333")
    info += ["present_us."+k for k in "gap take mark l2 flip finish total".split()]
    checks = {}
    for group, limit in (("first", 5), ("steady", 2)):
        zero.extend([group+".op4_errors", group+".aborted"])
        fields = [group+"."+k for k in ("pending", "ready", "phase_miss", "nophase_miss")]
        if all(k in d for k in fields):
            pending, ready, phase, other = map(d.get, fields)
            if pending+ready:
                d[group+".miss_pct"] = 100*(phase+other)/(pending+ready)
        checks[group] = grade(d.get(group+".miss_pct"), limit)
    if d.get("scan_n") and "scan_dhw1" in d:
        d["r_scan_permille"] = 1000*d["scan_dhw1"]/d["scan_n"]
    checks["scan"] = verdict(995 <= d["r_scan_permille"] <= 1000 if "r_scan_permille" in d else None)
    checks.update({k: grade(d.get(k), 0) for k in zero})
    info += ["flip_dhw1", "flip_dhw2", "flip_dhw_gt2", "tile4_n", "dpt_n"]
    checks["coverage"] = verdict(True if not (a.keys()-d.keys()) and all(k in d for k in info) and
                                 all(d.get(k) for k in ("flip_n", "op4", "present_us.total",
                                                        "sync.call", "vbl.irq_to_thread")) else None)
    return worst(checks.values()), dict(delta=d, checks=checks,
        missing=sorted(set(info+zero)-d.keys()), reset=sorted(k for k in a if k in b and b[k]<a[k]))


def trace_rows(path, schema):
    tree = ET.parse(path)
    cols = [x.text for x in tree.findall(f".//schema[@name='{schema}']/col/mnemonic")]
    if not cols:
        raise ValueError("missing "+schema)
    refs = {x.get("id"): x for x in tree.iter() if x.get("id")}
    for row in tree.findall(".//row"):
        if len(row) != len(cols):
            raise ValueError("bad xctrace row")
        yield {key: refs[cell.get("ref")] if cell.get("ref") else cell
               for key, cell in zip(cols, row)}


def trace_result(root, pid, presented):
    times = [int(r["start"].text) for r in trace_rows(root/"frames.xml", "hitches-frame-lifetimes")]
    if not presented or len(times) < .95*presented or max(times)-min(times) < 13e9:
        raise ValueError("incomplete Animation Hitches frame coverage")
    types = Counter()
    total = 0
    for row in trace_rows(root/"hitches.xml", "hitches"):
        process = row["process"]
        owner = process.findtext("pid") or process.get("fmt", "")
        if not re.search(rf"\b{pid}\b", owner):
            raise ValueError("unattributed hitch: "+owner)
        duration = int(row["duration"].text)
        if duration <= 0:
            raise ValueError("invalid hitch duration")
        total += duration
        label = row["narrative-description"]
        types[label.text or label.get("fmt") or "unknown"] += 1
    # Instruments exports durations in ns, not a precomputed ratio. Exclude six idle periods.
    return dict(hitch_ms_s=total/1e6/12, active_s=12, frames=len(times),
                count=sum(types.values()), types=dict(types), source="xctrace hitches duration / active s")


def run(*args, timeout=30):
    p = sp.run(args, text=True, capture_output=True, timeout=timeout, errors="replace")
    if p.returncode:
        raise RuntimeError(f"{args[0]} exit {p.returncode}: {p.stderr[-1200:]} {p.stdout[-500:]}")
    return p.stdout.strip()


def sysctl(key):
    return run("sysctl", "-n", "debug."+key)


def snapshot(root, name):
    raw = {"start_ns": time.monotonic_ns(), "errors": {}}
    full_keys = [f"debug.{k}" for k in KEYS]
    p = sp.run(["sysctl", "-i", *full_keys], text=True, capture_output=True, timeout=10, errors="replace")
    parsed = parse_sysctl_batch_output(p.stdout or "", full_keys)
    for key in KEYS:
        fk = f"debug.{key}"
        if fk in parsed:
            raw[key] = parsed[fk]
        else:
            raw["errors"][key] = f"missing sysctl {fk}"
    raw["end_ns"] = time.monotonic_ns()
    (root/name).write_text(json.dumps(raw, indent=2))
    return raw


def wait_for(path, proc, seconds):
    end = time.monotonic()+seconds
    while time.monotonic() < end and proc.poll() is None:
        if path.exists():
            return True
        time.sleep(.025)
    return False


def stop(proc):
    if proc and proc.poll() is None:
        proc.kill()
        proc.wait()


def burst(root, add, startup_bin=None):
    name = f"hacktion.gate.{os.getpid()}"
    trace = root/"animation.trace"
    recorder = None
    exe = startup_bin or (root/PROBES[0])
    with (root/"record.log").open("w") as log, (root/"scroll.log").open("w") as err:
        proc = sp.Popen([exe, name], cwd=root, stderr=err)
        try:
            if not wait_for(root/"ready", proc, 12):
                raise RuntimeError("probe startup failed, see scroll.log")
            try:
                recorder = sp.Popen(["xcrun", "xctrace", "record", "--template", "Animation Hitches",
                    "--no-prompt", "--output", trace, "--attach", str(proc.pid),
                    "--notify-tracing-started", name, "--time-limit", "20s"], cwd=root,
                    stdout=log, stderr=sp.STDOUT)
                traced = wait_for(root/"tracing", recorder, 22)
            except OSError as e:
                traced = False
                print(e, file=log, flush=True)
            before = snapshot(root, "T0.json")
            (root/"go").touch()
            rc = proc.wait(timeout=24)
            after = snapshot(root, "T1.json")
            if rc:
                raise RuntimeError(f"probe exit {rc}, see scroll.log")
            add(1, "T0→T1", lambda: kernel(before, after))
            data = json.loads((root/"frames.json").read_text())
            def present():
                stats = client(data)
                return grade(stats["all"]["hitch_ms_s"]), stats
            add(0, "presentedTime", present)

            def apple():
                if not recorder or recorder.wait(timeout=120) or not traced:
                    raise RuntimeError("recording unavailable or late: "+(root/"record.log").read_text())
                for schema, filename in (("hitches", "hitches.xml"), ("hitches-frame-lifetimes", "frames.xml")):
                    run("xcrun", "xctrace", "export", "--input", trace, "--xpath",
                        f'/trace-toc/run[@number="1"]/data/table[@schema="{schema}"]',
                        "--output", root/filename, timeout=60)
                stats = trace_result(root, proc.pid, sum(f[-1]>0 for f in data["frames"]))
                return grade(stats["hitch_ms_s"]), stats
            add(0, "xctrace", apple)
            # Diagnostic artifact only. Preserve the existing gate verdicts.
            try:
                from frame_timeline import analyze
                timeline = analyze(root)
                output = root/"frame_timeline.json"
                output.write_text(json.dumps(timeline, allow_nan=False))
                print(output, "long intervals", len(timeline["long_frames"]), flush=True)
            except Exception as e:
                print("frame timeline unavailable:", e, file=sys.stderr, flush=True)
        finally:
            stop(proc)
            stop(recorder)


def audit_logs_combined(window="10m"):
    """Fetch both Sandbox GPU-bundle denials and AppleACPIEC timeouts in a single `log show` scan."""
    predicate = (
        'process == "kernel" AND ('
        '(eventMessage CONTAINS[c] "AppleACPIEC" AND (eventMessage CONTAINS[c] "timeout" OR eventMessage CONTAINS[c] "timed out")) '
        'OR (eventMessage CONTAINS[c] "deny" AND (eventMessage CONTAINS[c] "GPUBundles" OR eventMessage CONTAINS[c] "NVMTLDriver"))'
        ')'
    )
    raw = run("/usr/bin/log", "show", "--last", window, "--style", "compact",
              "--predicate", predicate, timeout=60)
    if not raw.startswith("Timestamp"):
        raise ValueError("missing log header")
    lines = raw.splitlines()[1:]
    sandbox_hits = [line for line in lines if re.search(r"Sandbox.*deny", line, re.I)]
    ec_hits = [line for line in lines if re.search(r"AppleACPIEC", line, re.I)]
    return (verdict(not sandbox_hits), sandbox_hits), (verdict(not ec_hits), ec_hits)


def processes():
    output = run("ps", "-U", str(os.getuid()), "-o", "pid=,comm=")
    # Electron also launches generic "Helper" executables. Never persist argv.
    argv = run("ps", "-ww", "-U", str(os.getuid()), "-o", "pid=,args=")
    gpu = {line.split()[0] for line in argv.splitlines() if "--type=gpu-process" in line.split()}
    targets = []
    for line in output.splitlines():
        pid, path = line.split(None, 1)
        name = Path(path).name
        if pid not in gpu and not re.search(r"^(Finder|ControlCenter|Spotlight|VTDecoder.*|.*WebKit.GPU|"
                         r".*Helper \(GPU\)|Electron|Safari|Google Chrome|firefox|Microsoft Edge|Arc|Brave Browser)$", name):
            continue
        targets.append((pid, name))
    if not targets:
        return "UNVERIFIED", {}

    by_pid = {pid: set() for pid, _ in targets}
    found = {}
    try:
        files = run("/usr/sbin/lsof", "-nP", "-p", ",".join(pid for pid, _ in targets), "-Fn", timeout=10)
        cur_pid = None
        for ln in files.splitlines():
            if not ln:
                continue
            tag, val = ln[0], ln[1:]
            if tag == "p":
                cur_pid = val if val in by_pid else None
            elif tag == "n" and cur_pid is not None:
                for lib in ("NVMTLDriver", "libvulkan_intel.dylib"):
                    if val.endswith("/" + lib):
                        by_pid[cur_pid].add(lib)
        for pid, name in targets:
            libs = [lib for lib in ("NVMTLDriver", "libvulkan_intel.dylib") if lib in by_pid[pid]]
            found[name+" "+pid] = dict(status="PASS" if len(libs)==2 else "WARN", loaded=libs)
    except (OSError, RuntimeError, sp.TimeoutExpired) as e:
        for pid, name in targets:
            found[name+" "+pid] = dict(status="UNVERIFIED", error=str(e))
    return worst(x["status"] for x in found.values()), found


def display():
    with ThreadPoolExecutor(max_workers=2) as pool:
        f_tree = pool.submit(run, "ioreg", "-p", "IOService", "-w0")
        f_acpi = pool.submit(run, "ioreg", "-p", "IOACPIPlane", "-l", "-w0")
        tree, acpi = f_tree.result(), f_acpi.result()
    if "IORegistryEntry" not in tree or "IOACPI" not in acpi:
        raise ValueError("missing IORegistry planes")
    forbidden = sorted(set(re.findall(r"PNLF|APP0002|AppleIntelPanelA", tree+acpi)))
    panel = bool(re.search(r"\+-o AppleBacklightDisplay .*?, active,", tree))
    return verdict(panel and not forbidden), dict(forbidden=forbidden, AppleBacklightDisplay=panel)


def parse_pacing(raw):
    """Prefer explicit machine fields, filling gaps from the original sysctl text."""
    text = raw.strip() if isinstance(raw, str) else ""
    if text.startswith("{"):
        try:
            fields = json.loads(text)
        except ValueError:
            return "UNVERIFIED", {"error": "invalid pacing JSON"}
    else:
        fields = {k: v.strip('"') for k, v in re.findall(
            r'\b(\w+)\s*=\s*("[^"]*"|vblank interrupt|[^\s,;]+)', text)}
    legacy = re.search(r"source:\s*([^,]+),\s*pipe\s+(\w+)\b.*?mode\s+([\d.]+)\s*Hz", text, re.S)
    poll = re.search(r"fallbacks to polling\s+(\d+)\b", text)

    def field(*keys, fallback=None):
        return next((fields[k] for k in keys if k in fields), fallback)

    source = field("source", fallback=legacy[1] if legacy else None)
    pipe = field("pipe", fallback=legacy[2] if legacy else None)
    hz = field("mode_hz", "hz", "mode", fallback=legacy[3] if legacy else None)
    polling = field("polling", "poll_fallbacks", "polling_fallbacks", "fallbacks_to_polling",
                    fallback=poll[1] if poll else None)
    missing = [key for key, value in (("source", source), ("pipe", pipe), ("mode_hz", hz),
                                      ("polling", polling)) if value is None]
    if missing:
        return "UNVERIFIED", dict(error="missing pacing fields", missing=missing)
    if not (isinstance(source, str) and source.strip() and isinstance(pipe, str) and pipe.strip()
            and re.fullmatch(r"[0-9]+(?:\.[0-9]+)?", str(hz))
            and re.fullmatch(r"[0-9]{1,20}", str(polling)) and math.isfinite(float(hz))):
        return "UNVERIFIED", dict(error="invalid pacing fields")
    source = source.strip().replace("_", " ")
    mode = f"source: {source}, pipe {pipe}, mode {hz} Hz"
    return verdict(source == "vblank interrupt" and pipe == "A" and abs(float(hz)-120) < .1
                   and int(polling) == 0), dict(mode=mode, polling=int(polling))


def pacing():
    return parse_pacing(sysctl("intelxefb_pacing"))


def properties(key, expected):
    raw = sysctl(key)
    fields = dict(re.findall(r"(\w+)=(\S+)", raw))
    return worst(verdict(fields[k]==str(v) if k in fields else None)
                 for k,v in expected.items()), raw


def schedule():
    data = json.loads(run(sys.executable, "-B", HERE/"scheduler_qos_bench.py", "--quick", "--json"))
    if data["intel_hybrid_cores"]["status"] != "observed":
        return "UNVERIFIED", data
    return verdict(data["ui_residency"]-data["spill_penalty"] >= .95
                   and data["pipe_rtt_p99_us"] <= 1000), data


def smc():
    raw, refresh = fresh_snapshot()
    values = smc_domains({"flmhpm.smc": raw})
    states = {"valid": "PASS", "failed": "FAIL", "unverified": "UNVERIFIED"}
    return worst(states[v["status"]] for v in values.values()), dict(
        raw=raw, refresh=refresh, domains=values)


def hid():
    raw = run("ioreg", "-rc", "IOHIDDevice", "-l")
    devices = sorted(set(re.findall(r'"Product" = "([^"]*(?:Trackpad|Touchpad)[^"]*)"', raw, re.I)))
    return verdict(True if devices else None), devices


def drift():
    raw = run(sys.executable, "-B", TOOLS/"drift.py")
    state = "WARN" if "[drift]" in raw or "amfi=0x" in raw else (
        "PASS" if raw.count("[match]")==3 and "unknown" not in raw else "UNVERIFIED")
    return state, raw.splitlines()


def benchmark(root, name, exe=None):
    target = exe or (root/name)
    p = sp.run([target, "--quick", "--json"], capture_output=True, text=True, timeout=40)
    if not p.stdout.strip():
        raise RuntimeError(f"{name} exit {p.returncode} {p.stderr[-500:]}")
    data = json.loads(p.stdout)
    if data.get("status")=="unverified":
        return "UNVERIFIED", data
    if name == PROBES[1]:
        ok = data["passed"] == 21 and data["failed"] == []
    elif name == PROBES[2]:
        ok = (0 < data["surface_roundtrip_us"] <= 1000 and data["glass9_Gpix_s"] >= .90
              and data["vec4_GBs"] >= 28)
    elif name == PROBES[3]:
        ok = data["late"] == data["overloads"] == 0
    else:
        ok = data["status"] == "observed" and data["effective_hz"] > 0
    return verdict(ok and p.returncode==0), data


def _build_gate_probes(keys_and_names):
    from hacktion_lib.probes import _cached_native_probe, default_probe_cache_dir
    cache_dir = default_probe_cache_dir()

    def _build_one(item):
        key, name = item
        src = TOOLS / probes.source_path(key)
        rc, exe = _cached_native_probe(src, cache_dir, runner=run)
        if rc != 0:
            raise RuntimeError(f"probe build failed for {name} (rc={rc})")
        return name, exe

    built = {}
    errors = {}
    with ThreadPoolExecutor(max_workers=max(1, min(len(keys_and_names), 5))) as pool:
        futs = [(name, pool.submit(_build_one, (key, name))) for key, name in keys_and_names]
        for name, fut in futs:
            try:
                _, exe = fut.result()
                built[name] = exe
            except Exception as e:
                errors[name] = e
    return built, errors


def cts_verdict(row, *, wake=False):
    if not isinstance(row, dict):
        return "UNVERIFIED", row
    mode = row.get("evidence_mode")
    gaps = row.get("cts_v_required") or []
    if mode == "failed" or row.get("status") == "failed":
        return "FAIL", row
    if (wake or row.get("collector") == "system_cts_probe.wake"
            or any(k in row for k in ("sleep_count", "user_wake_count", "s0ix_driver", "s0ix_sleep_count", "lpit_status"))):
        recovery, reason = cts.wake_evidence(row)
        if recovery != "observed_auto":
            return ("FAIL" if recovery == "failed" else "UNVERIFIED"), dict(row, reason=reason)
    if mode == "observed_auto" and not gaps:
        return "PASS", row
    return "UNVERIFIED", row


def wifi_telemetry():
    cw_res = cts.collect(cts._corewlan_snapshot)
    if isinstance(cw_res, dict) and "evidence_mode" in cw_res:
        return cts_verdict(cw_res)
    w = cts.collect(lambda: cts.wifi(cw_res))
    r = cts.collect(lambda: cts.rssi(cw_res))
    combined = dict(wifi=w, default_rssi=r)
    if w.get("evidence_mode") == "failed" or r.get("evidence_mode") == "failed":
        return "FAIL", combined
    if (w.get("evidence_mode") == "observed_auto" and not (w.get("cts_v_required") or [])
            and r.get("evidence_mode") == "observed_auto"):
        return "PASS", combined
    return "UNVERIFIED", combined


def live(fast=False):
    root = Path(tempfile.mkdtemp(prefix=time.strftime("hacktion-gate-%Y%m%d-%H%M%S-"), dir="/tmp"))
    print(root, flush=True)
    dims = [dict(name=name, checks={}) for name in NAMES]

    def add(i, name, check):
        try:
            state, data = check()
            json.dumps(data, allow_nan=False)
        except Exception as e:
            state, data = "UNVERIFIED", str(e)
        dims[i]["checks"][name] = dict(status=state, evidence=data)
        brief = data
        if isinstance(data, dict) and "checks" in data:
            brief = {k: v for k,v in data["checks"].items() if v != "PASS"}
            brief.update({k:v for k,v in data["delta"].items() if k.endswith(
                ("miss_pct", "gt2000", "gt8333", "r_scan_permille")) and v})
        elif name == "scheduler" and isinstance(data, dict):
            brief = {k:data.get(k) for k in ("ui_residency", "spill_penalty", "pipe_rtt_p99_us")}
            brief["reason"] = data.get("intel_hybrid_cores", {}).get("reason")
        print(f"{i+1} {state:10} {name} {brief}", flush=True)

    probe_pairs = list(zip(probes.GATE, PROBES))
    if fast:
        # Skip building the GUI scroll_burst_120hz probe in --fast mode.
        probe_pairs = [pair for pair in probe_pairs if pair[1] != PROBES[0]]

    probe_bins, build_errors = _build_gate_probes(probe_pairs)
    for name, err in build_errors.items():
        add(0 if name==PROBES[0] else 2 if name in PROBES[1:3] else 6, name+" build",
            lambda e=err: ("UNVERIFIED", str(e)))

    def _platform_loaded():
        try:
            from hacktion_lib.status import _loaded_kexts_fast
            fast_map = _loaded_kexts_fast()
        except Exception:
            fast_map = None
        if fast_map is not None:
            lines = []
            if "FLMHPlatform" in fast_map:
                ver, uid = fast_map["FLMHPlatform"]
                lines.append(f"com.flmh.FLMHPlatform ({ver}) {uid}")
            if "FLMHHybridPM" in fast_map:
                ver, uid = fast_map["FLMHHybridPM"]
                lines.append(f"com.flmh.FLMHHybridPM ({ver}) {uid}")
            return verdict(
                fast_map.get("FLMHPlatform", ("", ""))[0] == "1.0.0"
                and "FLMHHybridPM" not in fast_map
            ), lines
        raw = run("kmutil", "showloaded")
        lines = [s for s in raw.splitlines() if "com.flmh." in s]
        return verdict(bool(re.search(r"com\.flmh\.FLMHPlatform \(1\.0\.0\)", raw))
                       and "FLMHHybridPM" not in raw), lines

    # Overlap non-invasive telemetry with probe execution in a background pool.
    # In --live mode, run the kernel log audit AFTER exercised workloads complete so errors
    # emitted during burst/Metal/audio/HID probes are never missed.
    log_window = "2m" if fast else "10m"
    with ThreadPoolExecutor(max_workers=14) as bg:
        fut_logs = bg.submit(audit_logs_combined, log_window) if fast else None
        fut_plat = bg.submit(_platform_loaded)
        fut_proc = bg.submit(processes)
        fut_disp = bg.submit(display)
        fut_hid_dev = bg.submit(hid)
        fut_drift = bg.submit(drift)
        fut_smc = bg.submit(smc)
        fut_vt = bg.submit(lambda: cts_verdict(cts.collect(lambda: cts.video(True))))
        fut_cam = bg.submit(lambda: cts_verdict(cts.collect(cts.camera)))
        fut_gest = bg.submit(lambda: cts_verdict(cts.collect(cts.gestures)))
        fut_usbc = bg.submit(lambda: cts_verdict(cts.collect(cts.usb_c)))
        fut_wifi = bg.submit(wifi_telemetry)
        fut_wake = bg.submit(lambda: cts_verdict(cts.collect(cts.wake), wake=True))

        if fast:
            add(0, "burst", lambda: ("UNVERIFIED", "skipped in --fast mode; run --live for GUI scroll + xctrace"))
            add(1, "T0→T1", lambda: ("UNVERIFIED", "skipped in --fast mode; run --live for T0→T1 burst delta"))
            # Run short cached probes concurrently in --fast mode to stay within 2–3.5s.
            fut_pixel = bg.submit(benchmark, root, PROBES[1], probe_bins.get(PROBES[1]))
            fut_gpu = bg.submit(benchmark, root, PROBES[2], probe_bins.get(PROBES[2]))
            fut_audio = bg.submit(benchmark, root, PROBES[3], probe_bins.get(PROBES[3]))
            fut_hid_probe = bg.submit(benchmark, root, PROBES[4], probe_bins.get(PROBES[4]))
            fut_sched = bg.submit(schedule)
            add(2, PROBES[1], fut_pixel.result)
            add(2, PROBES[2], fut_gpu.result)
            add(2, "VideoToolbox", fut_vt.result)
        else:
            try:
                burst(root, add, startup_bin=probe_bins.get(PROBES[0]))
            except Exception as e:
                for i in (0, 1):
                    add(i, "burst", lambda err=e: ("UNVERIFIED", str(err)))
            for name in PROBES[1:3]:
                add(2, name, lambda n=name: benchmark(root, n, probe_bins.get(n)))
            add(2, "VideoToolbox", fut_vt.result)
            fut_sched = bg.submit(schedule)
            fut_audio = bg.submit(benchmark, root, PROBES[3], probe_bins.get(PROBES[3]))
            fut_hid_probe = bg.submit(benchmark, root, PROBES[4], probe_bins.get(PROBES[4]))
            # Wait for remaining active probes before collecting the post-workload log audit.
            for fut in (fut_sched, fut_audio, fut_hid_probe):
                try:
                    fut.result()
                except Exception:
                    pass
            fut_logs = bg.submit(audit_logs_combined, log_window)

        add(3, "loaded", fut_proc.result)
        def _sandbox_log():
            return fut_logs.result()[0]
        def _ec_log():
            return fut_logs.result()[1]
        add(3, f"Sandbox {log_window}", _sandbox_log)
        add(4, "IORegistry", fut_disp.result)
        add(4, "backlight", lambda: properties("intelxefb_backlight_stats", dict(published=1, aux_fail=0, valid=1)))
        add(4, "Pipe A", pacing)
        add(4, "Tile4", lambda: properties("intelxefb_tile4_stats", dict(dpt_enabled=1)))
        add(5, "FLMHPlatform", fut_plat.result)
        add(5, "SMC", fut_smc.result)
        def epp():
            values = [sysctl("flmhpm."+key) for key in ("epp", "epp_bat", "route")]
            return verdict(values==["48","128","1"]), values
        add(5, "EPP AC/BAT + route", epp)
        add(5, "scheduler", fut_sched.result)
        add(6, "CoreAudio", fut_audio.result)
        add(6, "IOHIDDevice", fut_hid_dev.result)
        add(6, "HID 2s", fut_hid_probe.result)
        add(6, "Gestures", fut_gest.result)
        add(6, "Camera", fut_cam.result)
        add(6, "USB-C", fut_usbc.result)
        add(6, "Wi-Fi", fut_wifi.result)
        add(6, f"AppleACPIEC {log_window}", _ec_log)
        add(7, "drift", fut_drift.result)
        add(7, "S0ix/Wake", fut_wake.result)

    add(7, "Apple Silicon", lambda: (
        "UNVERIFIED", "缺少经验证的真机白果对照样本 (apple.source=apple-physical & source_verified=true)"
    ))
    for i, dim in enumerate(dims, 1):
        dim["status"] = worst(c["status"] for c in dim["checks"].values())
        label = dim["status"]
        if sys.stdout.isatty():
            color = {"PASS":32, "WARN":33, "UNVERIFIED":36, "FAIL":31}[label]
            label = f"\033[{color}m{label}\033[0m"
        print(i, label, dim["name"])
    state = worst(d["status"] for d in dims)
    # A single snapshot cannot prove residency or replace the active workload checks.
    telemetry = collect_telemetry()
    for line in summary_lines(telemetry):
        print("diagnostic " + line)
    path = root/"report.json"
    path.write_text(json.dumps(dict(status=state, dimensions=dims, telemetry=telemetry),
                               ensure_ascii=False, indent=2))
    print(state, path)
    return 0 if state=="PASS" else 1


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument("--offline", action="store_true")
    group.add_argument("--live", action="store_true")
    group.add_argument("--fast", action="store_true",
                       help="Fast non-invasive snapshot + cached short probes (skips GUI burst & xctrace)")
    args = parser.parse_args()
    if args.offline:
        sys.exit(sp.call([sys.executable, "-B", TOOLS/"verify.py"]))
    sys.exit(live(fast=args.fast))
