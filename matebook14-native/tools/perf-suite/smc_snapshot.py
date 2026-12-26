"""Read FLMHPlatform cached telemetry without ever accepting expired data."""
import re
import subprocess
import time

MAX_AGE_MS = 2000
SMC_DOMAINS = ("pkg_temp", "gt_temp", "p_pkg", "p_ia", "p_gt", "fan0", "fan1")


def fields_of(text):
    fields = {}
    for token in text.split() if isinstance(text, str) else ():
        key, sep, value = token.partition("=")
        if sep:
            fields[key] = value if key not in fields else ""
    return fields


def domain_status(name, state, age, value):
    if state in ("hw_read_failed", "stale") or (type(value) is int and value < 0):
        return "failed"
    if state != "valid" or type(age) is not int or type(value) is not int:
        return "unverified"
    limit = 250000 if name.startswith("p_") else 65535 if name.startswith("fan") else 255
    return "valid" if 0 <= age <= MAX_AGE_MS and value <= limit else "failed"


def smc_domains(raw):
    """Keep legacy readings visible without treating ambiguous zeros as valid."""
    fields = fields_of(raw.get("flmhpm.smc") if isinstance(raw, dict) else None)
    fans = fields.get("fans", "").split("/")
    result = {}
    for name in SMC_DOMAINS:
        state = fields.get(name + "_state")
        age = fields.get(name + "_age_ms", "")
        age = int(age) if re.fullmatch(r"[0-9]{1,20}", age) else None
        value = fields.get(name)
        if value is None and name.startswith("fan") and len(fans) == 2:
            value = fans[int(name[-1])]
        suffix = "mW" if name.startswith("p_") else ""
        match = re.fullmatch(r"(-?[0-9]{1,6})" + suffix, value or "")
        value = int(match[1]) if match else None
        status = domain_status(name, state, age, value)
        vsmc = fields.get("vsmc")
        if (vsmc is not None and vsmc != "1") or (status == "valid" and vsmc != "1"):
            status = "failed"
        if (name == "gt_temp" and fields.get("gt_valid") == "0") or (
            name.startswith("fan") and fields.get("fan_valid") == "0"
        ):
            status = "failed"
        result[name] = dict(state=state, age_ms=age, value=value, status=status)
    return result


def oldest_age_ms(raw):
    """Derive the replay field from one snapshot of the seven required sensors."""
    ages = [d["age_ms"] for d in smc_domains(raw).values()]
    return None if None in ages else max(ages)


def read_raw(timeout):
    try:
        return subprocess.check_output(
            ["sysctl", "-n", "debug.flmhpm.smc"], stderr=subprocess.DEVNULL,
            text=True, timeout=timeout,
        ).strip()
    except (OSError, subprocess.SubprocessError):
        return None


def fresh_snapshot(domains=SMC_DOMAINS, *, reader=read_raw, clock=time.monotonic,
                   sleep=time.sleep, budget=2.0):
    """A first read can schedule the idle worker. Never retry real HW failures."""
    start = clock()
    deadline = start + budget
    reads = 0
    initial = {}
    raw = None
    while True:
        left = deadline - clock()
        if left <= 0:
            break
        raw = reader(min(left, 0.5))
        reads += 1
        fields = fields_of(raw)
        values = smc_domains({"flmhpm.smc": raw})
        if reads == 1:
            initial = {k: dict(state=values[k]["state"], age_ms=values[k]["age_ms"]) for k in domains}
        if fields.get("vsmc") != "1":
            break
        retry = False
        for key in domains:
            state, age = values[key]["state"], values[key]["age_ms"]
            if state in ("stale", "unpolled", "rapl_baseline_pending") or (
                    state == "valid" and age is not None and age > MAX_AGE_MS):
                retry = True
            elif values[key]["status"] != "valid":
                # Do not hide a failed sensor behind a later good snapshot.
                retry = False
                break
        if not retry:
            break
        left = deadline - clock()
        if left <= 0.1:
            break
        sleep(0.1)
    return raw, dict(reads=reads, elapsed_ms=round(1000*(clock()-start), 2), initial=initial)
