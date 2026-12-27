"""Read-only six-ruler snapshot. Saved observations never become current boot evidence."""
from __future__ import annotations

import argparse
from datetime import datetime, timezone
import json
import math
from pathlib import Path
import re
from statistics import median
import subprocess
import sys

TOOLS = Path(__file__).resolve().parents[1]
if not __package__:
    sys.path.insert(0, str(TOOLS))
if str(TOOLS / "perf-suite") not in sys.path:
    sys.path.insert(0, str(TOOLS / "perf-suite"))

import hardware_snapshot as hardware
from hacktion_lib.counters import _COUNTER_SYSCTL_KEYS, parse_counters
from hacktion_lib.status import _sysctl_batch
from hacktion_lib.usb_train import LADDER
from smc_snapshot import smc_domains

LABELS = {
    "graphics": "图形 / 120 Hz",
    "compute": "计算 / 媒体",
    "cpu": "混合调度",
    "input": "音频 / 输入",
    "io": "网络 / 存储 / I/O",
    "power": "电源 / 温控 / 休眠",
}
KEYS = tuple(dict.fromkeys((
    *_COUNTER_SYSCTL_KEYS, *hardware.KEYS, "kern.osversion", "kern.sched", "kern.sleeptime", "kern.waketime",
    "hw.physicalcpu", "hw.logicalcpu", "hw.nperflevels", "debug.hc_mode", "debug.hc_smt", "debug.hc_tput",
    "debug.flmhpm.kbd", "debug.flmhpm.merge", "debug.intelxefb_pacing", "debug.intelxefb_tile4_stats",
    "debug.intelxefb_hdr_stats", "debug.intelxefb_frame_trace_summary", "debug.intelxe.disp_boost_stats",
    *(f"hw.perflevel{i}.{key}" for i in (0, 1) for key in ("name", "physicalcpu", "logicalcpu")),
)))
DECODE_VARIANTS = frozenset(("av1", "av1-10", "h264", "hevc", "hevc10", "vp9", "vp9-10"))
BOARD = TOOLS.parent / "board/flmh-2024/hardware.json"
LOCKED = "锁屏状态未签收可见 WindowServer 呈现"


def interface_count():
    # This opaque OID has no text output. It includes virtual interfaces and
    # says nothing about link state, Wi-Fi throughput or negotiated rates.
    try:
        data = subprocess.check_output(["sysctl", "-bn", "net.link.generic.system.ifcount"],
                                       stderr=subprocess.DEVNULL, timeout=3)
        if len(data) == 4:
            return int.from_bytes(data, sys.byteorder)
    except (OSError, subprocess.SubprocessError):
        pass
    return None


def select(row, names):
    return {k: row.get(k) for k in names.split()}


def observed(row):
    """Drop unsupported fields without dropping measured zeroes."""
    result = {}
    for key, value in row.items():
        if isinstance(value, dict):
            value = observed(value)
        if value is not None and value != "" and value != {}:
            result[key] = value
    return result


def ruler(values, pending, gaps):
    return dict(live_verified=observed(values), merged_pending_reboot=pending, gap_vs_apple_silicon=gaps)


def archived_media(raw):
    if not isinstance(raw, dict):
        return None
    decode, encode = raw.get("decode"), raw.get("encode")
    if not isinstance(decode, dict) or not isinstance(encode, dict):
        return None
    variants = decode.get("variants")
    if (not isinstance(variants, list) or not variants or not all(isinstance(v, str) and v for v in variants)
            or len(set(variants)) != len(variants)):
        return None
    matched, frames = decode.get("matched"), decode.get("frames")
    if type(matched) is not int or type(frames) is not int or not 0 <= matched <= frames or not frames:
        return None
    return dict(source=hardware.MEDIA_BASELINE.name, captured=raw.get("captured"), build=raw.get("build"),
                status=raw.get("status"), decode=dict(variants=variants, matched=matched, frames=frames,
                covered=len(DECODE_VARIANTS.intersection(variants)), expected=len(DECODE_VARIANTS)),
                encode={key: select(value, "frames submitted kbps target_kbps rate_status")
                        for key, value in encode.items() if isinstance(value, dict)},
                direct_h264=raw.get("direct_h264"), scope=raw.get("scope"), gaps=raw.get("gaps", []))


def build_scorecard(sc, *, interfaces=None, records=None):
    """Parse only. Neither collect_counters nor the privileged Wi-Fi collector is called."""
    sc = {k: v for k, v in sc.items() if isinstance(v, str) and v.strip()}
    counters = parse_counters(sc)
    hw = hardware.telemetry(sc)
    records = dict(records or {})
    media = archived_media(hw["videotoolbox_baseline"])
    if media:
        records["media"] = media
    timing = counters["display_120hz"]
    # Never infer complete phase coverage from a legacy counter subset.
    if any(timing[k] is None for k in ("vbl_due", "vbl_nophase", "vbl_unknown")):
        for key in ("vbl_total", "vbl_checked", "vbl_miss_pct", "vbl_nophase_pct"):
            timing.pop(key, None)
    scan = re.search(r"period \d+ ns \((\d{1,4}(?:\.\d+)?) Hz\)", sc.get("debug.intelxefb_pacing", ""))
    tile = hardware.fields(sc.get("debug.intelxefb_tile4_stats", ""))
    trace = hardware.fields(sc.get("debug.intelxefb_frame_trace_summary", ""))
    hdr = hardware.fields(sc.get("debug.intelxefb_hdr_stats", ""))
    boost = dict(re.findall(r"\b(\w+) (\d+)(?=\s|$)", sc.get("debug.intelxe.disp_boost_stats", "")))
    psr, dmc = hw["psr"], hw["dmc"]
    sched = counters["sched_io"]
    kbd = hardware.fields(sc.get("debug.flmhpm.kbd", ""))
    domains = smc_domains({"flmhpm.smc": sc.get("debug.flmhpm.smc")})
    valid = {k: v["value"] for k, v in domains.items() if v["status"] == "valid"}

    def number(key):
        return hardware.integer(sc.get(key))

    def sleep_event(key):
        match = re.search(r"\bsec\s*=\s*(\d+)", sc.get(key, ""))
        return int(match[1]) > 0 if match else None

    levels = {}
    for i in (0, 1):
        prefix = f"hw.perflevel{i}."
        levels[str(i)] = dict(name=sc.get(prefix+"name"), physical=number(prefix+"physicalcpu"),
                              logical=number(prefix+"logicalcpu"))
    pending_display = []
    if psr.get("psr2_active") != 1 or dmc.get("dc_state_en") in (None, "00000000"):
        pending_display.append("PSR2 / DC5–6 与 VRR 互斥待 USB 启动验证")
    display_gaps = ["实体 Mac 同负载帧节奏、切模及长期错帧率"]
    sync = counters["gpu_sync"]
    if (sync.get("tlb_inring"), sync.get("bind_async"), sync.get("irq_wake")) != (1, 2, 1):
        display_gaps.append("TLB、绑定与中断唤醒未处于 7D55 默认组合，需核对运行参数与保护回退")
    if sync.get("watchdog_bans"):
        display_gaps.append(f"本次启动 GPU 看门狗已封禁 {sync['watchdog_bans']} 个队列")
    if records.get("pacing", {}).get("locked") is True:
        display_gaps.insert(0, LOCKED)
    elif not records.get("pacing", {}).get("shown"):
        display_gaps.insert(0, "无可见呈现记录，" + LOCKED)
    compute_gaps = ["HDR10、P3、PQ、HLG 首帧元数据与实体 Mac 媒体对照",
                    "本次快照未测试普通进程直接启动 VideoToolbox"]
    if records.get("pixel", {}).get("passed") != 21:
        compute_gaps.append("本次未提供完整通过的 21 项像素记录")
    compute_gaps.append("更多应用的冷首帧与零 LLVM 覆盖" if "cold" in records else "未导入冷首帧与零 LLVM 实测")
    cpu = hw["cpu_idle"]
    rulers = {
        "graphics": ruler(dict(
            scan_hz=float(scan[1]) if scan else None,
            timing=timing, panel=counters["color_panel"],
            tile4=select(tile, "dpt_enabled t4_flips underruns plane_faults ats_faults fault_fallback"),
            scan=select(trace, "flip_n flip_dhw1 flip_dhw2 flip_dhw_gt2 tile4_n dpt_n flip_p99_us"),
            retirement=hw["flip_retirement"], sync=counters["gpu_sync"],
            boost={k: int(boost[k]) for k in ("held", "ineffective", "hold_left_ms", "holdfails") if k in boost}),
            pending_display, display_gaps),
        "compute": ruler(dict(hdr=select(hdr, "ready active rgha_flips sdp_on aux_hdr_on"),
                              color=select(hardware.fields(sc.get("debug.nmxaccel_color_stats", "")),
                                           "tx_l10r tx_rgha degamma_ok degamma_fail")),
                         [],
                         compute_gaps),
        "cpu": ruler(dict(scheduler=sc.get("kern.sched"), physical=number("hw.physicalcpu"),
                          logical=number("hw.logicalcpu"), nperflevels=number("hw.nperflevels"),
                          levels=levels, hc_mode=number("debug.hc_mode"), hc_smt=number("debug.hc_smt"),
                          hc_tput=number("debug.hc_tput"), **select(sched, "hc_boost bg_e bg_p fg_e fg_p")),
                     [], ["短窗 coexist 不能签收长期前台 QoS 与后台隔离"]),
        "input": ruler(dict(keyboard=select(kbd, "hid_attached hid_bad_report readback_mismatch last_error")),
                       [], ["触控板回报率、手势和音频 RT 长时 jitter / late / overload 未签收"]),
        "io": ruler(dict(interfaces_including_virtual=interfaces), [],
                    ["Wi-Fi 协商速率未测（未提权），蓝牙、NVMe、USB-C、雷电吞吐与延迟未测"]),
        "power": ruler(dict(package_ticks=cpu["pkg"], hwp=cpu["hwp"], hwp_merge=number("debug.flmhpm.merge"),
                            gpu_idle=hw["gpu_idle"], psr=psr, dmc=dmc, smc=valid,
                            smc_age_ms={k: domains[k]["age_ms"] for k in valid},
                            sleep_seen=sleep_event("kern.sleeptime"), wake_seen=sleep_event("kern.waketime")),
                       ["USB 阶梯 " + " → ".join(LADDER) + "，启动来源与各档结果未核验"],
                       ["需定时驻留和整机睡醒对照，单点计数不代表驻留率"] +
                       (["SMC 缺失或过期 " + ", ".join(k for k in domains if k not in valid)]
                        if len(valid) != len(domains) else [])),
    }
    return dict(schema=1, captured_utc=datetime.now(timezone.utc).isoformat(timespec="seconds"),
                build=sc.get("kern.osversion"), apple_silicon_reference=None,
                rulers=rulers, recorded=records, signoff=False)


def cold_record(doc):
    # Recompute from the trials, never treat an absent mapping flag or a
    # failed child as evidence of zero LLVM. Keep prewarmed arms separate.
    if doc.get("schema") != 1 or doc.get("metric") != "main_to_gpu_completion_ms":
        raise ValueError("unknown cold-frame schema")
    trials = doc.get("trials")
    if not isinstance(trials, list) or not trials:
        raise ValueError("missing cold-frame trials")
    groups, hashes, pids = {}, {}, set()
    for row in trials:
        if not isinstance(row, dict) or "error" in row:
            raise ValueError("failed cold-frame trial")
        work, arm, pid = row.get("workload"), row.get("arm"), row.get("pid")
        ms, digest = row.get("first_frame_ms"), row.get("pixel_sha256")
        if (type(pid) is not int or pid <= 0 or pid in pids or
                not all(isinstance(v, str) and re.fullmatch(r"[\w+-]+", v) for v in (work, arm)) or
                type(ms) not in (float, int) or not 0 < ms < math.inf or
                not isinstance(digest, str) or not re.fullmatch("[a-f0-9]{64}", digest) or
                hashes.setdefault(work, digest) != digest or type(row.get("libLLVM_mapped")) is not bool):
            raise ValueError("inconsistent cold-frame evidence")
        pids.add(pid)
        groups.setdefault(arm, {}).setdefault(work, []).append(row)
    return dict(driver_sha256=doc.get("driver_sha256"), arms={
        arm: dict(samples=sum(map(len, workloads.values())),
                  llvm_mapped=sum(r["libLLVM_mapped"] for group in workloads.values() for r in group),
                  median_ms={k: round(median(r["first_frame_ms"] for r in group), 2)
                             for k, group in workloads.items()})
        for arm, workloads in groups.items()})


def read_record(path):
    if not path.is_file() or path.stat().st_size > 16*1024*1024:
        raise ValueError(f"invalid evidence file {path}")
    doc = json.loads(path.read_text())
    if not isinstance(doc, dict):
        raise ValueError(f"expected a JSON object in {path}")
    return doc


def archive(kind, path):
    doc = read_record(path)
    if kind == "cold":
        data = cold_record(doc)
    elif kind == "pixel":
        n, errors = doc.get("passed"), doc.get("failed")
        if (type(n) is not int or not 0 <= n <= 21 or not isinstance(errors, list)
                or n + len(errors) != 21 or doc.get("synthetic") or "error" in doc):
            raise ValueError("expected 21 real pixel cases")
        data = dict(passed=n, cases=21)
    elif kind == "coexist":
        from mixed_criticality_bench import judge
        row = doc.get("mixed_criticality")
        if (not isinstance(row, dict) or row.get("synthetic") or not all(
                isinstance(row.get(k), dict) and not row[k].get("synthetic") for k in ("baseline", "loaded"))):
            raise ValueError("missing coexist measurements")
        result = judge(row["baseline"], row["loaded"])
        if "score" not in result:
            raise ValueError("invalid coexist measurements")
        data = dict(score=result["score"], checks=result["checks"], status=result["evidence_mode"],
                    loaded=select(result["loaded"], "ui_p_ratio bg_p_ratio jitter_p99_us ipc_p99_us late overloads"))
    else:
        rows = doc.get("samples")
        if doc.get("schema") != 1 or not isinstance(rows, list) or not rows or not all(
                isinstance(row, dict) and isinstance(row.get("system"), dict) for row in rows):
            raise ValueError("invalid pacing evidence")
        states = []
        for row in rows:
            flags = row["system"].get("screen_locked", [])
            if not isinstance(flags, list) or any(v is not None and type(v) is not bool for v in flags):
                raise ValueError("invalid session state")
            states.extend(flags or [None])
        scroll = [row.get("client") for row in rows if row.get("workload") == "scroll"]
        fields = ("shown", "submitted", "gpu_completed", "discarded")
        if not scroll or not all(
                isinstance(r, dict) and all(type(r.get(k)) is int and r[k] >= 0 for k in fields)
                and r["submitted"] > 0 and r["shown"] + r["discarded"] <= r["submitted"]
                and r["gpu_completed"] <= r["submitted"] for r in scroll):
            raise ValueError("incomplete scroll evidence")
        data = dict(locked=True if True in states else False if states and all(s is False for s in states) else None,
                    captured=doc.get("captured_utc"), **{k: sum(r[k] for r in scroll) for k in fields})
    return dict(source=str(path), **data)


def collect(args):
    records = {kind: archive(kind, path) for kind in ("pixel", "cold", "pacing", "coexist")
               if (path := getattr(args, kind, None))}
    try:
        records["board"] = select(read_record(BOARD), "board wifi nvme audio")
    except (OSError, ValueError):
        pass
    return build_scorecard(_sysctl_batch(KEYS), interfaces=interface_count(), records=records)


def compact(data):
    def show(row, *names):
        return "/".join(str(row[k]) if row.get(k) is not None else "?" for k in names)

    live = {k: v["live_verified"] for k, v in data["rulers"].items()}
    g, compute, cpu, inputs, io, power = (live[k] for k in LABELS)
    timing, panel, retire = (g.get(k, {}) for k in ("timing", "panel", "retirement"))
    gpu, psr, dmc, smc = (power.get(k, {}) for k in ("gpu_idle", "psr", "dmc", "smc"))
    levels = cpu.get("levels", {})
    names = [f"{show(level,'name')} {show(level,'physical','logical')}" for level in levels.values()]
    lines = [
        f"六项原生标尺  {data['build'] or '?'}  {data['captured_utc']}  ? 未测  缺实体 Apple Silicon 对照",
        "标尺                 本机只读快照（累计量按本次启动，功耗与状态为瞬时值）",
        f"图形 / 120 Hz        {show(g,'scan_hz')} Hz  bpc/10bit/DPT {show(panel,'bpc','bpc10_active')}/"
        f"{show(g.get('tile4',{}),'dpt_enabled')}  色彩未处理 {show(panel,'color_unhandled')}  "
        f"退休 live/late {show(retire,'retired_live','retired_late')}",
        f"                     VBL 逾期/已检查 {show(timing,'vbl_miss','vbl_checked')}  模式/实际队列深度 {show(timing,'depth','effective_depth')}  "
        f"mark P50/P99 {show(timing,'mark_p50_us','mark_p99_us')} µs  "
        f"held/ineffective {show(g.get('boost',{}),'held','ineffective')}",
        f"计算 / 媒体          HDR ready/active {show(compute.get('hdr',{}),'ready','active')}  "
        f"fallback/漏 IRQ {show(g.get('sync',{}),'fallback_wakeups','missed_irq')}",
        f"混合调度             {show(cpu,'scheduler')}  物理/逻辑 {', '.join(names) or '?'}  "
        f"hcboost/mode {show(cpu,'hc_boost','hc_mode')}  前台 P/E {show(cpu,'fg_p','fg_e')}  后台 E/P {show(cpu,'bg_e','bg_p')}",
        f"音频 / 输入          键盘 HID 挂接/坏报告/回读差异 "
        f"{show(inputs.get('keyboard',{}),'hid_attached','hid_bad_report','readback_mismatch')}",
        f"网络 / 存储 / I/O    含虚拟接口 {show(io,'interfaces_including_virtual')}  协商速率与吞吐未测",
        f"电源 / 温控 / 休眠   PC2/3/6/7/8/9/10 {show(power.get('package_ticks',{}),*hardware.PC)}  "
        f"RC6/MC6 {show(gpu,'rc6','mc6')}",
        f"                     DMC {show(dmc,'ver')}  PSR2 就绪/活动 {show(psr,'psr2_ready','psr2_active')}  "
        f"FBC {show(psr,'fbc')}  DC {show(dmc,'dc_state_en')}",
        f"                     SMC {len(smc)}/7  包/GT {show(smc,'pkg_temp','gt_temp')} °C  "
        f"包/IA/GT {show(smc,'p_pkg','p_ia','p_gt')} mW  风扇 {show(smc,'fan0','fan1')} rpm",
        "已存记录（不参与本次启动签收）",
    ]
    saved = data["recorded"]
    if "board" in saved:
        lines.append("  板级清单  " + show(saved["board"], "board", "wifi", "nvme", "audio"))
    if "media" in saved:
        media = saved["media"]
        decode, encode = media["decode"], media["encode"]
        direct = media.get("direct_h264") or {}
        lines.append(f"  媒体 {media['captured']}  硬解覆盖 {show(decode,'covered','expected')}，匹配 {show(decode,'matched','frames')}  "
                     f"H.264 / HEVC CBR {show(encode.get('h264-cbr',{}),'kbps')} / {show(encode.get('hevc-cbr',{}),'kbps')} kbit/s  "
                     f"AV1 {show(encode.get('av1-vbr',{}),'frames','submitted')}  "
                     f"{media.get('scope') or '历史测试'} {media['status']}  直接启动 H.264 OSStatus {show(direct,'osstatus')}")
    else:
        lines.append("  硬解与码控基线未测")
    lines.append("  像素 " + (show(saved["pixel"], "passed", "cases") if "pixel" in saved else "未导入") +
                 "  冷首帧 " + ("各组 LLVM 映射/进程 " + "  ".join(
                     f"{k} {show(v,'llvm_mapped','samples')}" for k, v in saved["cold"]["arms"].items())
                     if "cold" in saved else "未导入"))
    if "coexist" in saved:
        row = saved["coexist"]
        load = row["loaded"]
        verdict = "通过" if all(row["checks"].values()) else "未通过"
        lines.append(f"  coexist {row['score']:.4f} {verdict}  UI/BG 占 P 核 {load['ui_p_ratio']:.2%}/{load['bg_p_ratio']:.2%}  "
                     f"CoreAudio jitter P99 {load['jitter_p99_us']:.2f} µs  late/overload {show(load,'late','overloads')}")
    else:
        lines.append("  coexist 与 CoreAudio RT 未导入")
    if "pacing" in saved:
        lines.append("  滚动 提交/GPU 完成/可见/丢弃 " + show(saved["pacing"], "submitted", "gpu_completed", "shown", "discarded"))
    for key, title in (("merged_pending_reboot", "已入仓待重启或重建验证"), ("gap_vs_apple_silicon", "对照与缺口")):
        lines.append(title)
        for k, r in data["rulers"].items():
            if r[key]:
                lines.append(f"  {LABELS[k]}  " + " · ".join(r[key]))
    return "\n".join(lines)


def main():
    parser = argparse.ArgumentParser(prog="hacktion scorecard", description=__doc__)
    parser.add_argument("--json", action="store_true", help="emit the complete snapshot")
    for name in ("pixel", "cold", "coexist", "pacing"):
        parser.add_argument("--" + name, type=Path, help=f"include an existing {name} JSON report as recorded evidence")
    try:
        args = parser.parse_args()
        data = collect(args)
        print(json.dumps(data, indent=2, ensure_ascii=False, allow_nan=False) if args.json else compact(data))
    except (ValueError, OSError) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    main()
