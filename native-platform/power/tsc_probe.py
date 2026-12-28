# SPDX-License-Identifier: MIT
"""Concurrent Darwin monotonic clock checks, without CPU affinity assumptions."""
from concurrent.futures import ThreadPoolExecutor
import ctypes
import json
import re
import subprocess
import threading

THREADS = 16
ROUNDS = 20000
SCOPE = "仅覆盖当前唤醒窗口，睡醒后单调性需经休眠循环验证。"


def stress(clock):
    barrier = threading.Barrier(THREADS, timeout=10)
    lock = threading.Lock()
    high = 0

    def worker():
        nonlocal high
        barrier.wait()
        errors = 0
        for _ in range(ROUNDS):
            # Compare only non-overlapping reads. Another worker may publish
            # a later tick while our native call runs with the GIL released.
            with lock:
                floor = high
            tick = clock()
            errors += tick < floor
            with lock:
                high = max(high, tick)
        return errors

    with ThreadPoolExecutor(THREADS) as pool:
        futures = [pool.submit(worker) for _ in range(THREADS)]
        return sum(f.result() for f in futures)


def inspect_log(raw):
    lines = [line for line in raw.splitlines() if re.search(r"\bTSC\b|\bTSC_", line, re.I)]
    errors = [line for line in lines if re.search(
        r"drift|skew|unstable|unsync|out of sync|not sync|backward|regress|mismatch|fail|error|"
        r"desync|inconsistent|non.monotonic|too (?:large|big)", line, re.I)]
    return dict(kernel_tsc_lines=len(lines), kernel_errors=errors,
                deadline_timer=any("TSC Deadline Timer supported and enabled" in s for s in lines))


def absolute_clock():
    # Darwin Python 3.9 monotonic_ns() subtracts a process-local origin.
    clock = ctypes.CDLL(None).mach_absolute_time
    clock.restype = ctypes.c_uint64
    clock.argtypes = []
    return clock


def sample():
    regressions = stress(absolute_clock())
    result = dict(threads=THREADS, samples=THREADS * ROUNDS, regressions=regressions,
                  scope=SCOPE, log_window="15m", log_truncated=True, log_timeout=False)
    try:
        raw = subprocess.check_output(
            ["/usr/bin/log", "show", "--last", result["log_window"], "--style", "compact",
             "--predicate", 'process == "kernel" AND eventMessage CONTAINS[c] "TSC"'],
            stderr=subprocess.PIPE, timeout=5)
        result.update(inspect_log(raw.decode(errors="replace")))
    except (OSError, subprocess.SubprocessError) as exc:
        result.update(log_timeout=isinstance(exc, subprocess.TimeoutExpired),
                      log_error=str(exc), kernel_tsc_lines=None, kernel_errors=None,
                      deadline_timer=None)
    return result


def monotonic_passed(result):
    return (isinstance(result, dict) and result.get("threads") == THREADS
            and result.get("samples") == THREADS * ROUNDS
            and type(result.get("regressions")) is int and result["regressions"] == 0
            and (result.get("kernel_errors") == [] or
                 (bool(result.get("log_error")) and result.get("kernel_errors") is None)))


def passed(result):
    # Tier 2 acceptance still requires positive kernel evidence.
    return (monotonic_passed(result)
            and type(result.get("kernel_tsc_lines")) is int and result["kernel_tsc_lines"] > 0
            and result.get("kernel_errors") == [])


if __name__ == "__main__":
    snapshot = sample()
    print(json.dumps(snapshot, ensure_ascii=False, indent=2))
    raise SystemExit(0 if monotonic_passed(snapshot) else 1)
