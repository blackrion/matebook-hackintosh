"""Read-only parsers shared by the idle governor, status and native diagnostics."""
import json
from pathlib import Path
import re

from idle_powermetrics import STATES
from smc_snapshot import fields_of

PC = tuple("pc" + str(i) for i in STATES)
UINT64_MAX = 2**64 - 1
IDLE = "debug.flmhpm.idle_diag"
GPU = "debug.intelxe.idle_diag"
CST = "debug.flmhpm.cstate_info"
POOL = "debug.intelxefb_vram_pool"
RETIRE = "debug.nmxaccel_retire_stats"
PANEL = "debug.intelxefb_panel_snapshot"
PSR = "debug.intelxefb_psr_stats"
DMC = "debug.intelxefb_dmc_stats"
KEYS = (POOL, RETIRE, IDLE, CST, GPU, PANEL, PSR, DMC)
MEDIA_BASELINE = Path(__file__).resolve().parents[2] / "docs/mtl-media-baseline.json"


def integer(text):
    if not isinstance(text, str) or not re.fullmatch(r"(?:\d{1,20}|0[xX][\da-fA-F]{1,16})", text):
        return None
    n = int(text, 16 if text.lower().startswith("0x") else 10)
    return n if n < UINT64_MAX else None


def fields(line):
    result = {}
    for k, v in re.findall(r"\b(\w+)=([^\s(),]+)", line):
        result[k] = integer(v) if k not in result else None
    return result


def parse_flmh(text, cstates=""):
    # boot[n] contains its own pc2= and must never overwrite the live value.
    text = text or ""
    lines = text.splitlines()
    head = fields(lines[0].split("boot[", 1)[0]) if lines else {}
    cst = fields(cstates)
    cores = {}
    for key, a, b, age in re.findall(r"\bc(\d{1,4}):(\d+)/(\d+)@(\d+)ms\b", text):
        cpu = int(key)
        if cpu in cores:
            cores[cpu] = None
        else:
            cores[cpu] = dict(cc6=integer(a), cc7=integer(b), age_ms=integer(age))
    return dict(uptime=head.get("uptime_ms"), epoch=head.get("epoch"), cores=cores,
                seen_cpus=head.get("seen_cpus"), advancing_cc67_cpus=head.get("advancing_cc67_cpus"),
                stale_cpus=head.get("stale_cpus"), boot_pc2=boot_checkpoints(text),
                pkg={k: head.get(k, cst.get(k)) for k in PC}, c1d=cst.get("c1d"),
                limit=head.get("e2_lim", cst.get("lim")), hwp=head.get("hwp_on"))


def parse_gpu(text):
    raw = fields(text)
    live = raw.get("up") == 1 and raw.get("suspended") == 0
    counters = {}
    for key in ("rc6", "mc6"):
        value = raw.get(key + "_raw")
        valid = raw.get(key + "_valid") == 1 and value is not None and value < 0xffffffff
        counters[key] = value if live and valid else None
    # The instantaneous states are not residency percentages or tick counters.
    state = {k: raw.get(k) if counters[k] is not None and raw.get(k) in (0, 1) else None
             for k in counters}
    return dict(counters=counters, **state, up=raw.get("up"), suspended=raw.get("suspended"), forcewake={
        k: raw.get(k) if live else None for k in ("fw_gt", "fw_media", "fw_gtonly")
    })


def boot_checkpoints(text):
    """A pending, repeated or unreadable checkpoint has no valid PC2 reading."""
    points = {}
    for index, value in re.findall(r"\bboot\[([0-5])\]=(\S+)", text):
        m = re.fullmatch(r"ms:(\d+):pc2=(\d+):on=([01]):resc=(\d+)(?::d=(\d+))?", value)
        if index in points or not m:
            points[index] = None
            continue
        ms, pc2, on, resc, delta = (integer(v) for v in m.groups())
        points[index] = dict(ms=ms, pc2=pc2, hwp_on=on, rescaled=resc, delta=delta)
    return points


def _counters(values, keys):
    return {key: integer(values.get(key)) for key in keys.split()}


def display_power(sc):
    panel = fields_of(sc.get(PANEL))
    psr = fields_of(sc.get(PSR))
    dmc = fields_of(sc.get(DMC))
    # A legacy panel snapshot can report enablement without readiness or entry.
    for key, alias in (("enabled", "psr"), ("active", "psr_active"), ("psr2_active", "psr2"),
                       ("vrr_on", "on"), ("fbc", "fbc")):
        psr.setdefault(key, panel.get(alias))
    for key in ("loaded", "ver"):
        dmc.setdefault(key, panel.get("dmc_" + key))
    psr_values = _counters(psr, "enabled requested active psr2_ready psr2_active vrr_on fbc timeouts aux_failures")
    dmc_values = _counters(dmc, "enabled loaded loads failures dc_requested dc_failures")
    dc = dmc.get("dc_state_en", "").lower()
    if dc.startswith("0x"):
        dc = dc[2:]
    dmc_values["dc_state_en"] = dc if re.fullmatch("[0-9a-f]{8}", dc) and dc != "ffffffff" else None
    version = dmc.get("ver") or ""
    dmc_values["ver"] = version if re.fullmatch(r"\d+\.\d+", version) else None
    for src, dest in ((psr, psr_values), (dmc, dmc_values)):
        dest["reason"] = src.get("reason") or None
    return psr_values, dmc_values


def _media_line(baseline):
    dec, enc = baseline["decode"], baseline["encode"]
    av1 = enc["av1-vbr"]
    direct = baseline.get("direct_h264") or {}
    cbr = "/".join(str(enc.get(key, {}).get("kbps", "?")) for key in ("h264-cbr", "hevc-cbr"))
    return (f"VideoToolbox recorded {baseline['captured']} {baseline['device']} {baseline['build']} "
            f"({baseline.get('scope', 'recorded run')}: {baseline['status']}) | decode={dec['matched']}/{dec['frames']} | "
            f"VBR kbit/s H.264={enc['h264-vbr']['kbps']} HEVC={enc['hevc-vbr']['kbps']} "
            f"target={enc['hevc-vbr']['target_kbps']} | AV1={av1['frames']}/{av1['submitted']} "
            f"rate_status={av1['rate_status']} | CBR H.264/HEVC={cbr} kbit/s | "
            f"direct H.264={direct.get('status', 'unverified')} OSStatus={direct.get('osstatus', '?')}")


def recorded_media():
    """Read dated evidence only. Never start a codec session or grade a saved run."""
    try:
        data = json.loads(MEDIA_BASELINE.read_text())
        if isinstance(data, dict) and data.get("device") == "8086:7D55":
            _media_line(data)  # An incomplete archive must not prevent a live gate report.
            return data
    except (OSError, ValueError, TypeError, KeyError):
        pass
    return None


def telemetry(sc):
    psr, dmc = display_power(sc)
    pool = _counters(fields_of(sc.get(POOL)),
                     "uma_discrete desc_allocs desc_frees desc_active_bytes hits misses "
                     "active_bytes cached_bytes peak_cached_bytes prewarmed")
    retirement = _counters(fields_of(sc.get(RETIRE)),
                           "armed retired_live retired_late retired_abandoned distinct_sids_recent "
                           "stale_cookie_ignored same_sid_consecutive")
    return dict(vram_pool=pool, flip_retirement=retirement,
                cpu_idle=parse_flmh(sc.get(IDLE) or "", sc.get(CST) or ""),
                gpu_idle=parse_gpu(sc.get(GPU) or ""), psr=psr, dmc=dmc,
                missing=[k for k in KEYS if not sc.get(k)], videotoolbox_baseline=recorded_media())


def summary_lines(snapshot):
    def show(value):
        return "n/a" if value is None else str(value)

    def group(row, keys):
        return " ".join(f"{k}={show(row.get(k))}" for k in keys.split())

    pool, retired = snapshot["vram_pool"], snapshot["flip_retirement"]
    yield "UMA " + group(pool, "uma_discrete desc_allocs desc_active_bytes") + " | contiguous " + group(
        pool, "cached_bytes hits misses")
    yield "NMX flip " + group(retired, "armed retired_live retired_late retired_abandoned distinct_sids_recent")
    cpu, gpu = snapshot["cpu_idle"], snapshot["gpu_idle"]
    yield "CC6/7 " + group(cpu, "advancing_cc67_cpus seen_cpus stale_cpus") + " | " + group(cpu["pkg"], " ".join(PC))
    if cpu["boot_pc2"]:
        yield "PC2 boot " + " ".join(
            f"[{idx}]={show(row['pc2'])}@{show(row['ms'])}ms" if row else f"[{idx}]=n/a"
            for idx, row in cpu["boot_pc2"].items())
    yield "GT " + group(gpu["forcewake"], "fw_gt fw_media") + " | " + group(gpu, "rc6 mc6")
    yield "PSR " + group(snapshot["psr"], "enabled active psr2_ready psr2_active vrr_on fbc reason")
    yield "DMC " + group(snapshot["dmc"], "ver loaded dc_requested dc_state_en failures dc_failures")
    baseline = snapshot["videotoolbox_baseline"]
    yield _media_line(baseline) if baseline else "VideoToolbox recorded baseline unavailable"
