"""Alternating local JSON probes and offline paired comparisons."""
import argparse
import hashlib
import json
import math
import os
import platform
import selectors
import signal
import subprocess
import sys
import time
from statistics import median

SCHEMA = "matebook-experiment-v1"
MAX_BYTES = 1024 * 1024


def require(condition, message="invalid experiment"):
    if not condition:
        raise ValueError(message)


def unique(items):
    obj = dict(items)
    require(len(obj) == len(items), "duplicate JSON key")
    return obj


def number(value):
    require(type(value) in (int, float) and abs(value) <= 1e100, "invalid number")
    return value


def decode(raw):
    return json.loads(raw, object_pairs_hook=unique, parse_constant=number,
                      parse_float=lambda s: number(float(s)))


def label(s):
    return isinstance(s, str) and 0 < len(s) <= 128 and s.strip() == s and s.isprintable()


def settings(e):
    require(type(e["pairs"]) is int and 1 <= e["pairs"] <= 100, "pairs must be 1..100")
    require(0.01 <= number(e["timeout"]) <= 300, "timeout must be 0.01..300 seconds")
    require(label(e["metric"]) and e["metric"] not in ("metric", "unit", "direction")
            and label(e["unit"]) and e["direction"] in ("higher", "lower"),
            "invalid metric, unit or direction")
    require(type(e["argv"]) is dict and set(e["argv"]) == {"A", "B"})
    for cmd in e["argv"].values():
        require(isinstance(cmd, list) and 1 <= len(cmd) <= 128 and
                all(isinstance(s, str) and "\0" not in s for s in cmd) and cmd[0].strip()
                and len(json.dumps(cmd)) <= 16384, "expected a nonempty JSON argv")


def probe(cmd, e):
    try:
        with subprocess.Popen(cmd, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                              stderr=subprocess.DEVNULL, start_new_session=True) as proc:
            deadline = time.monotonic() + e["timeout"]
            raw = bytearray()
            try:
                with selectors.DefaultSelector() as sel:
                    sel.register(proc.stdout, selectors.EVENT_READ)
                    while True:
                        left = deadline - time.monotonic()
                        if left <= 0:
                            if proc.poll() is None or not sel.select(0):
                                return {"error": "timeout"}
                        elif not sel.select(left):
                            return {"error": "timeout"}
                        chunk = os.read(proc.stdout.fileno(), 65536)
                        if not chunk:
                            break
                        raw.extend(chunk)
                        if len(raw) > MAX_BYTES:
                            return {"error": "output_limit"}
                code = proc.wait(timeout=max(0.05, deadline - time.monotonic()))
                if code:
                    return {"error": "exit", "code": code}
            finally:
                if proc.returncode is None:
                    try:
                        os.killpg(proc.pid, signal.SIGKILL)
                    except (ProcessLookupError, PermissionError):
                        pass
    except subprocess.TimeoutExpired:
        return {"error": "timeout"}
    except OSError:
        return {"error": "os_error"}
    try:
        data = decode(raw)
        require(isinstance(data, dict))
        for key in ("metric", "unit", "direction"):
            if key in data:
                require(data[key] == e[key])
        for key in ("synthetic", "mock", "simulated", "fixture", "dry_run", "error"):
            require(key not in data or data[key] is False or data[key] is None)
        if "failed" in data:
            require(data["failed"] is False or data["failed"] is None or data["failed"] == [])
        for key in ("ok", "success", "valid"):
            require(key not in data or data[key] is True)
        if "status" in data:
            require(data["status"] in ("ok", "pass", "success", "observed"))
        return {"value": number(data[e["metric"]])}
    except (ValueError, TypeError, KeyError, RecursionError):
        return {"error": "invalid_probe"}


def run(args):
    e = dict(schema=SCHEMA, metric=args.metric, unit=args.unit, direction=args.direction,
             pairs=args.pairs, timeout=args.timeout, argv={"A": decode(args.a), "B": decode(args.b)},
             started_ns=time.time_ns(), samples=[], environment={
                 "host": hashlib.sha256(platform.node().encode()).hexdigest(),
                 "system": platform.system(), "release": platform.release(),
                 "machine": platform.machine(), "python": platform.python_version()})
    settings(e)
    for i in range(e["pairs"]):
        for arm in ("BA" if i % 2 else "AB"):
            result = probe(e["argv"][arm], e)
            e["samples"].append(dict(pair=i, arm=arm, metric=e["metric"], unit=e["unit"],
                                     direction=e["direction"], **result))
    e["summary"] = compare(e)
    return e, e["summary"]["exit_code"]


def distribution(values):
    if not values:
        return None
    ordered = sorted(values)
    return {"median": median(ordered), "p95": ordered[math.ceil(.95 * len(values)) - 1],
            "p99": ordered[math.ceil(.99 * len(values)) - 1]}


def median_interval(values):
    # Largest symmetric rank cut with Binomial(n, 1/2) tail <= 0.025.
    n = len(values)
    ordered = sorted(values)
    tail = 0
    interval = None
    for k in range(n // 2):
        tail += math.comb(n, k)
        if 40 * tail > 2 ** n:
            break
        interval = [ordered[k], ordered[-1-k]]
    return interval


def compare(e):
    require(isinstance(e, dict) and e["schema"] == SCHEMA)
    require(set(e) - {"summary"} == {"schema", "metric", "unit", "direction", "pairs",
            "timeout", "argv", "started_ns", "samples", "environment"})
    settings(e)
    env = e["environment"]
    require(isinstance(env, dict) and set(env) == {"host", "system", "release", "machine", "python"}
            and all(map(label, env.values())))
    require(len(env["host"]) == 64 and all(c in "0123456789abcdef" for c in env["host"]))
    require(type(e["started_ns"]) is int and e["started_ns"] > 0)
    require(isinstance(e["samples"], list) and len(e["samples"]) == 2 * e["pairs"])
    a, b = [], []
    base = {"pair", "arm", "metric", "unit", "direction"}
    for i in range(e["pairs"]):
        pair = {}
        for arm, s in zip("BA" if i % 2 else "AB", e["samples"][2*i:2*i+2]):
            require(isinstance(s, dict) and type(s["pair"]) is int and s["pair"] == i
                    and s["arm"] == arm and all(s[k] == e[k] for k in ("metric", "unit", "direction")))
            if "error" in s:
                if s["error"] == "exit":
                    require(set(s) == base | {"error", "code"} and type(s["code"]) is int and s["code"] != 0)
                else:
                    require(set(s) == base | {"error"} and s["error"] in
                            ("timeout", "output_limit", "os_error", "invalid_probe"))
            else:
                require(set(s) == base | {"value"})
                pair[arm] = number(s["value"])
        if len(pair) == 2:
            a.append(pair["A"])
            b.append(pair["B"])
    deltas = [y-x if e["direction"] == "lower" else x-y for x, y in zip(a, b)]
    interval = median_interval(deltas)
    center = median(deltas) if deltas else None
    failed = e["pairs"] - len(a)
    if failed or not interval:
        status = "inconclusive"
    elif interval[0] > 0:
        status = "regression"
    elif interval[1] <= 0:
        status = "no_regression"
    else:
        status = "inconclusive"
    return dict(metric=e["metric"], unit=e["unit"], direction=e["direction"], valid_pairs=len(a),
                failed_pairs=failed, insufficient=interval is None, A=distribution(a), B=distribution(b),
                degradation=distribution(deltas), ci95=interval,
                noise_mad=median(abs(d-center) for d in deltas) if deltas else None,
                status=status, exit_code={"no_regression": 0, "regression": 1, "inconclusive": 2}[status])


def load(path):
    if path == "-":
        raw = sys.stdin.buffer.read(MAX_BYTES + 1)
    else:
        with open(path, "rb") as stream:
            raw = stream.read(MAX_BYTES + 1)
    require(len(raw) <= MAX_BYTES, "evidence too large")
    return decode(raw)


def bisect(paths):
    require(2 <= len(paths) <= 100, "supply 2..100 chronological experiments")
    previous = 0
    statuses = []
    for path in paths:
        e = load(path)
        summary = compare(e)
        identity = (e["metric"], e["unit"], e["direction"], e["environment"],
                    e["argv"]["A"], e["pairs"], e["timeout"])
        if previous:
            require(identity == baseline and previous < e["started_ns"], "incompatible or unordered history")
        baseline = identity
        previous = e["started_ns"]
        statuses.append(summary["status"])
    first = statuses.index("regression") if "regression" in statuses else None
    bracket = None
    if first and "inconclusive" not in statuses[:first]:
        bracket = paths[first-1:first+1]
    code = 1 if bracket else 2 if first is not None or "inconclusive" in statuses else 0
    return dict(interval=bracket, statuses=statuses, exit_code=code,
                limitation="First observed transition only. No checkout or causal attribution."), code


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    sub = parser.add_subparsers(dest="action", required=True)
    runner = sub.add_parser("run", allow_abbrev=False)
    for flag in ("a", "b", "metric", "unit"):
        runner.add_argument("--" + flag, required=True)
    runner.add_argument("--direction", choices=("higher", "lower"), required=True)
    runner.add_argument("--pairs", type=int, default=12)
    runner.add_argument("--timeout", type=float, default=10)
    sub.add_parser("compare").add_argument("file")
    sub.add_parser("bisect").add_argument("files", nargs="+")
    args = parser.parse_args()
    try:
        if args.action == "run":
            result, code = run(args)
        elif args.action == "compare":
            result = compare(load(args.file))
            code = result["exit_code"]
        else:
            result, code = bisect(args.files)
        print(json.dumps(result, allow_nan=False))
        return code
    except (ValueError, TypeError, KeyError, OSError, RecursionError, OverflowError) as exc:
        print(json.dumps({"error": str(exc), "exit_code": 2}))
        return 2


if __name__ == "__main__":
    sys.exit(main())
