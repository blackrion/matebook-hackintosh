#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Read a mounted Data volume offline. Pass B14 preflight JSON with --preflight."""
import argparse
import json
from pathlib import Path
import re
import struct

ROOT = Path("/Volumes/XeTier3 - Data/Users/Shared/tier3-diag")
UUID = r"[0-9a-fA-F]{8}(?:-[0-9a-fA-F]{4}){3}-[0-9a-fA-F]{12}"
# Diagnostic::Step and the two snapshot contracts in XeGraphics/hw/Diag.hpp.
STEPS = "Unknown Start PCI GOPProbe GGTT Force GuC IRQ FamilyStart Online Sleep Resume Stop".split()
GPU_FIELDS = """ggtt_base ggtt_valid_present ggtt_invalid_high wopcm_size wopcm_offset guc_status
    media_wopcm_size media_wopcm_offset media_guc_status irq_reg irq_value""".split()
GOP_FIELDS = "gop_conf gop_ddi gop_ctl gop_misc gop_h gop_v gop_surf gop_live gop_stride gop_size gop_pos gop_offset gop_dpa gop_stride_raw gop_reject_reason".split()
GOP_REJECTIONS = {1: "probe_unstable/bad", 2: "linear", 3: "fixedRefresh",
                  4: "present_pte/limit", 5: "live_drift"}
FIELDS = {
    "XeGraphics": GPU_FIELDS + """step failure pci_command pci_pmcsr_before pci_pmcsr sleep_d3hot_count
        wake_d0_count pm_error compositor_faults compositor_recoveries compositor_rebuilds
        context_capacity contexts_active compositor_guc_id contexts_quarantined contexts_banned
        contexts_restored contexts_refused context_submissions context_doorbells context_timeouts
        fault_action fault_extra fault_reg fault_ipehr fault_va
        gmd_id fw_gt0_ok fw_gt1_ok guc_stage ggtt_ok irq_mode wake_count""".split(),
    "XeFramebuffer": GOP_FIELDS + """step failure graphics_bound gop_base_hi gop_base_lo gop_width gop_height
        bpc mode_id depth_index pixel_format refresh_hz tile4_base edid_blocks
        agdc_selector agdc_result agdc_stream_configured agdc_port link_bpc rgb444 mode_switch_count
        mode_switch_ns mode_error brightness_1024 vbl_enabled pipe_active flip_drains flip_cancellations
        wake_first_frames flip_pending display_queued display_retired linear_retired color_commits color_readback_failures color_rollbacks
        psr2_exit_timeouts fbc_blocks psr2_requested""".split(),
}
TIMES = ("t0s", "t3s", "t15s", "t45s")
EARLY_PROBES = "XeGraphics XeFramebuffer GFX0 kmutil dmesg".split()
PROBES = EARLY_PROBES + "sw_vers disk counters log".split()
ACTIONS = {
    "Start": "核对 START、匹配属性与依赖",
    "PCI": "检查 PMCSR D0、内存解码和 BAR0 地址分配",
    "GOPProbe": "核对 GOP 基址、分辨率、步幅及交接记录",
    "GGTT": "核对 GGTT 映射和 GOP 页表",
    "Force": "检查 GT forcewake 应答",
    "GuC": "核对双 GT 固件、guc_stage 与 CT 应答日志",
    "IRQ": "检查 MSI/MSI-X、irq_mode 和回滚前的 irq_reg / irq_value",
    "FamilyStart": "核对系统图形族启动日志和服务绑定",
    "Sleep": "检查休眠与 D3hot 计数",
    "Resume": "检查唤醒 D0 和首帧恢复",
    "Stop": "查看前一快照和服务退出日志",
}


def read(path):
    try:
        return path.read_text(errors="replace").strip()
    except FileNotFoundError:
        return ""


def number(path):
    value = read(path)
    return int(value) if value.isdigit() else None


def stage(code):
    if code is None:
        return "缺失"
    return STEPS[code] if 0 < code < len(STEPS) else f"未知({code})"


def bar0(pci):
    # IOPCIDevice assigned-addresses contains five little-endian cells per BAR.
    match = re.search(r'"assigned-addresses"\s*=\s*<([\da-fA-F]+)>', pci)
    if match and len(match[1]) % 40 == 0:
        for reg, hi, lo, _, _ in struct.iter_unpack("<5I", bytes.fromhex(match[1])):
            if reg & 255 == 0x10:
                return hex(hi << 32 | lo)
    return None


def snapshot(directory, expected):
    issues = []
    pci = read(directory / "GFX0.txt")
    loaded = {}
    for line in read(directory / "kmutil.txt").splitlines():
        match = re.search(r'([\w.-]+)\s+\([^)]+\)', line)
        if match:
            uuid = re.search(UUID, line)
            loaded[match[1]] = uuid[0].upper() if uuid else None
    legacy = [key for key in loaded if re.search(r'IntelXe|NMXAccel', key, re.I)]
    if legacy:
        issues.append("旧驱动竞争加载 " + ", ".join(legacy) + "，核对实验卷 AuxKC 和引导注入")
    drivers = {}
    for driver, keys in FIELDS.items():
        bundle = "org.hacktion." + driver
        actual = loaded.get(bundle)
        wanted = expected.get(driver + ".kext")
        if bundle not in loaded:
            issues.append(driver + " 无加载记录，检查 kmutil 状态、AuxKC 与签名策略")
        elif not actual:
            issues.append(driver + " 加载 UUID 缺失，检查 kmutil 原文")
        elif wanted and wanted != actual:
            issues.append(driver + " UUID 不匹配，重新核对预检包和 AuxKC")
        values = {}
        source = None
        for name, raw in ((driver, read(directory / (driver + ".txt"))), ("GFX0", pci)):
            match = re.search(r'"' + driver + r'Diag"\s*=\s*\{([^{}]*)\}', raw)
            if match:
                source = name
                values = {k: int(v, 16 if v.lower().startswith("0x") else 10)
                          for k, v in re.findall(r'"(\w+)"\s*=\s*(0[xX][\da-fA-F]+|\d+)', match[1])}
                break
        missing = sorted(set(keys) - values.keys())
        step = stage(values.get("step"))
        failure = values.get("failure")
        drivers[driver] = dict(source=source, fields=values, missing=missing, step=step,
                               failure=stage(failure) if failure else None, expected_uuid=wanted,
                               uuid_match=actual == wanted if actual and wanted else None)
        if missing:
            issues.append(f"{driver} 缺 {len(missing)} 项，检查服务和 GFX0 快照")
        if failure or ("step" in values and step != "Online"):
            where = stage(failure) if failure else step
            reason = "失败" if failure else "最后阶段"
            issues.append(f"{driver} {where} {reason}，" + ACTIONS.get(where, "检查内核日志"))
    g = drivers["XeGraphics"]["fields"]
    f = drivers["XeFramebuffer"]["fields"]
    reject = f.get("gop_reject_reason")
    if reject:
        issues.append(f"XeFramebuffer GOP 拒绝 {reject} ({GOP_REJECTIONS.get(reject, '未知')})")
    pm = g.get("pci_pmcsr", 0xffff)
    d0 = None if pm == 0xffff else (pm & 3) == 0
    address = bar0(pci)
    if g.get("step") == 9 and not g.get("failure"):
        command = g.get("pci_command", 0xffff)
        if d0 is not True or command == 0xffff or not command & 2 or address in (None, "0x0"):
            issues.append("PCI 状态异常或不完整，" + ACTIONS["PCI"])
        if not g.get("ggtt_ok") or g.get("guc_stage") != 4 or not g.get("irq_mode"):
            issues.append("检查 GGTT、GuC 就绪状态和 IRQ 路由")
    if f.get("step") == 9 and not f.get("failure"):
        if not f.get("graphics_bound") or not f.get("pipe_active"):
            issues.append("检查 graphics_bound 和显示管线激活状态")
        if not f.get("edid_blocks") or f.get("brightness_1024", 0xffffffff) > 1024:
            issues.append("检查面板 EDID 和背光读回")
    probes = EARLY_PROBES if directory.name == "t3s" else PROBES
    statuses = {p: read(directory / (p + ".status")) for p in probes}
    failed = {p: status or "缺失" for p, status in statuses.items() if status != "0"}
    if failed:
        issues.append("采集异常，检查 .err 和 .status 文件 " + ", ".join(sorted(failed)))
    crumbs = []
    for probe in ("dmesg", "log"):
        for line in read(directory / (probe + ".txt")).splitlines():
            match = re.search(r"Xe(?:GFX|FB):.{1,240}", line)
            if match and match[0] not in crumbs:
                crumbs.append(match[0])
                if len(crumbs) == 128:
                    break
        if len(crumbs) == 128:
            break
    opened = bool(re.search(r'"XeFBServerOpened"\s*=\s*Yes\b', read(directory / "XeFramebuffer.txt")))
    if not opened:
        issues.append("缺 XeFBServerOpened，尚无 type=0 成功返回证据")
    if any("XeGFX: framebuffer prepare ok=0" in line for line in crumbs):
        issues.append("Family2 内部帧缓冲 prepare 失败，检查内核映射")
    if any(re.search(r"XeGFX: opened type=4 result=0x[1-9a-fA-F]", line) for line in crumbs):
        issues.append("Family2 显示客户端 type=4 打开失败")
    if any("XeGFX: pipe reject " in line or "XeGFX: pipe submit prepare error=" in line for line in crumbs):
        issues.append("显示事务被拒绝，核对 plane、资源来源和返回码")
    return dict(server_opened=opened, breadcrumbs=crumbs, loaded=loaded, legacy=legacy, drivers=drivers, pci_d0=d0, bar0=address,
                captured=number(directory / "captured.txt"), probe_errors=failed, issues=issues)


def diagnose(root, reports, preflight):
    sessions = [p for p in root.iterdir() if p.is_dir() and re.fullmatch(UUID, p.name)] if root.is_dir() else []

    def boot_time(p):
        return next((n for t in TIMES if (n := number(p / t / "boottime.txt"))), None)

    session = max(sessions, key=lambda p: boot_time(p) or p.stat().st_mtime, default=None)
    expected = {}
    if preflight:
        data = json.loads(preflight.read_text())
        expected = data["checks"]["auxkc"]["expected_uuids"]
        expected = {d + ".kext": expected[d + ".kext"].upper() for d in FIELDS}
        if not all(re.fullmatch(UUID, v) for v in expected.values()):
            raise ValueError("预检 UUID 无效")
    samples = {t: snapshot(session / t, expected) for t in TIMES if session and (session / t).is_dir()}
    issues = []
    crashes = []
    start = boot_time(session) if session else None
    if not session:
        issues.append("没有启动 UUID 目录，请检查挂载点、访问权限和 LaunchDaemon")
    if reports.is_dir():
        for path in reports.rglob("*"):
            if path.is_file() and (path.match("*.panic") or path.match("WindowServer*.ips")):
                if start is None or path.stat().st_mtime >= start:
                    crashes.append(str(path))
        for path in sorted(crashes):
            issues.append(f"发现 {Path(path).name}，优先核对崩溃时间、调用栈与加载 UUID")
    else:
        issues.append("无法检查 DiagnosticReports，请核对 Data 卷路径")
    if not start:
        issues.append("缺启动时间，崩溃报告归属待核对")
    if samples:
        issues.extend(list(samples.values())[-1]["issues"])
    for t in list(samples)[:-1]:
        if samples[t]["probe_errors"]:
            issues.append(f"{t} 采集异常，请检查探针状态")
    missing = [t for t in TIMES if t not in samples]
    if missing:
        issues.append("采样不完整，缺少 " + ", ".join(missing) + "，检查提前重启或 LaunchDaemon 中断")
    if not expected:
        issues.append("UUID 未核验，请用 --preflight 指定 B14 预检 JSON")
    return dict(boot_uuid=session.name if session else None, boot_time=start, samples=samples, crashes=sorted(crashes),
                issues=issues, summary="；".join(issues) or "双驱动 Online，UUID 匹配，未发现本次启动后的崩溃报告")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", nargs="?", type=Path, default=ROOT)
    parser.add_argument("--reports", type=Path)
    parser.add_argument("--preflight", type=Path)
    parser.add_argument("--json", action="store_true", help="只输出 JSON")
    args = parser.parse_args()
    reports = args.reports or args.root.resolve().parent.parent.parent / "Library/Logs/DiagnosticReports"
    try:
        result = diagnose(args.root, reports, args.preflight)
    except (OSError, ValueError, KeyError, TypeError, AttributeError) as exc:
        parser.error(f"诊断输入无效 {exc}")
    if args.json:
        print(json.dumps(result, ensure_ascii=False, indent=2))
        return
    print(result["boot_uuid"] or "启动未知", result["summary"])
    for time, sample in result["samples"].items():
        graphics, frame = (sample["drivers"][d] for d in FIELDS)
        g, f = graphics["fields"], frame["fields"]
        print(time, f"XeGraphics {graphics['step']} / XeFramebuffer {frame['step']}",
              f"D0={sample['pci_d0']} BAR0={sample['bar0'] or '未知'}",
              f"GOP={f.get('gop_width')}×{f.get('gop_height')} GGTT={g.get('ggtt_ok')}",
              f"GuC={g.get('guc_stage')} IRQ={g.get('irq_mode')} EDID={f.get('edid_blocks')}",
              f"背光={f.get('brightness_1024')} 绑定={f.get('graphics_bound')} 唤醒={g.get('wake_count')}")
        for crumb in sample["breadcrumbs"]:
            print("  " + crumb)
        if any(k in g for k in GPU_FIELDS):
            print("  " + " ".join(f"{k}={g[k]:#x}" for k in GPU_FIELDS if k in g))
        if any(k in f for k in GOP_FIELDS):
            print("  " + " ".join(f"{k}={f[k]:#x}" for k in GOP_FIELDS if k in f))


if __name__ == "__main__":
    main()
