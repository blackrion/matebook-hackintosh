#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Silent 25G342 inventory. No workloads, device opens for submission or policy changes."""
import argparse
import json
from pathlib import Path
import plistlib
import re
import subprocess
import sys

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(HERE), str(HERE/"io")]
from acceptance import collect_baseline as baseline, verify_tier2_live as tier
from io_probe import inventory
from scripts.verify_native_all import stage
from power import tsc_probe

LIMITS = {
    "display": "帧节奏、色彩精度、低功耗驻留",
    "media": "系统自动加载、硬件编解码与 VECS0 像素",
    "cpu": "直接跨核 TSC、睡醒与实际线程落核",
    "input": "手势、键盘交互与音频流延迟",
    "io": "吞吐、延迟与长期可靠性",
    "power": "深睡驻留、唤醒恢复与热稳态",
}


def collect():
    errors = {}

    def read(key, fn, default=None):
        try:
            return fn()
        except (OSError, subprocess.SubprocessError, *tier.PLIST_ERRORS) as exc:
            errors[key] = type(exc).__name__
            return default

    def command(*args):
        return tier.base.run(*args).decode().strip()

    def sysctl(key):
        return read(key, lambda: command("/usr/sbin/sysctl", "-n", key), "")

    roots = read("ioreg", lambda: plistlib.loads(tier.base.run("/usr/sbin/ioreg", "-al", "-p", "IOService")), [])
    if isinstance(roots, dict):
        roots = [roots]
    nodes = [path[-1] for root in roots for path in tier.base.walk(root)]
    report = read("profiler", lambda: json.loads(command("/usr/sbin/system_profiler",
                  "SPDisplaysDataType", "SPNVMeDataType", "-json")), {})
    wlan = read("CoreWLAN", lambda: json.loads(command("/usr/bin/osascript", "-l", "JavaScript", "-e",
                'ObjC.import("CoreWLAN"); let nic=$.CWWiFiClient.sharedWiFiClient.interface;'
                'JSON.stringify({interface:ObjC.unwrap(nic.interfaceName),'
                'phy_mode:Number(nic.activePHYMode),'
                'tx_mbps:Number(nic.transmitRate),power:Boolean(nic.powerOn)})')), {})
    loaded = read("kexts", lambda: command("/usr/bin/kmutil", "showloaded", "--list-only"), "")
    drivers = {name: bool(re.search(r"\."+name+r"\b", loaded)) for name in ("CPUFriend", "CPUFriendDataProvider")}
    probes = {}
    tier.vectors(probes, nodes, read("stock", lambda: plistlib.loads(tier.STOCK.read_bytes())), drivers)
    stats = {k: sysctl(k) for k in tier.EXPECTED}
    return dict(nodes=nodes, wlan=wlan, report=report, audio=read("audio", baseline.default_hal, None),
                review=read("review", lambda: stage("media", Path("/tmp")), {"status": "failed"}),
                panel=sysctl("debug.intelxefb_panel_snapshot"), gpu=sysctl("debug.intelxe.stats"),
                boot=sysctl("kern.bootsessionuuid"), vbl=sysctl("debug.nmxaccel_vbl_miss"),
                unhandled=sysctl("debug.nmxaccel_color_unhandled"),
                vectors=probes["xcpm_native_vectors"] if loaded else {}, stats=stats,
                regressions=read("clock", lambda: tsc_probe.stress(tsc_probe.absolute_clock())),
                settings=read("settings", lambda: command("/usr/bin/pmset", "-g"), ""),
                assertions=read("assertions", lambda: command("/usr/bin/pmset", "-g", "assertions"), ""),
                errors=errors, roots=roots)


def pick(obj, keys):
    return {key: obj.get(key) for key in keys.split()} if isinstance(obj, dict) else {}


def evaluate(data):
    nodes, report = data["nodes"], data["report"]

    def device(name):
        return tier.unique(nodes, "IOObjectClass", name)

    result = {}
    def row(name, ok, **values):
        result[name] = dict(status="ok" if ok else "check", observed=values, pending=LIMITS[name])

    gpu = next((g for g in report.get("SPDisplaysDataType", [])
                if g.get("spdisplays_device-id") == "0x7d55"), {})
    screens = [d for d in gpu.get("spdisplays_ndrvs", [])
               if d.get("spdisplays_connection_type") == "spdisplays_internal"]
    screen = (baseline.displays({"SPDisplaysDataType": [{"spdisplays_ndrvs": screens}]}) or [{}])[0]
    panel = pick(dict(re.findall(r"(\w+)=(\S+)", data["panel"])), "bpc bpc10_active psr2 fbc dmc_ver")
    bans = re.search(r"bans \d+ \(watchdog (\d+)\)", data["gpu"])
    wd = int(bans[1]) if bans else None
    miss = data.get("vbl", "")
    row("display", miss == "0" and screen.get("pixels") == "2880 x 1920" and screen.get("refresh_hz") == 120
        and screen.get("depth") == "CGSThirtyBitColor" and panel["bpc"] == "10"
        and all(panel[k] == "1" for k in ("bpc10_active", "psr2", "fbc"))
        and panel["dmc_ver"] not in (None, "0", "0.0") and data["unhandled"] == "0" and wd == 0,
        **screen, **panel, unhandled=data["unhandled"] or None, wd_ban=wd,
        vbl_miss=int(miss) if miss.isdecimal() else None)

    metal = gpu.get("spdisplays_mtlgpufamilysupport")
    va = any(n.get("IODVDBundleName") == "XeVADriver" and n.get("IOMatchCategory") == "IOAccelerator"
             for n in nodes)
    review = data["review"]
    row("media", metal == "spdisplays_metal3" and review["status"] == "verified" and va,
        metal=metal, offline_review=review["status"], XeVADriver_advertised=va)

    platform = device("FLMHPlatformNative")
    topology = [platform.get("CPUID"+k) for k in ("PCores", "ECores", "Threads")]
    vectors = data["vectors"]
    stats = data["stats"]
    row("cpu", topology == [4,8,16] and all(stats.get(k) == str(v) for k,v in tier.EXPECTED.items())
        and vectors.get("ok") and data["regressions"] == 0, P_E_T=topology,
        scheduler=stats.get("kern.sched"), xcpm=stats.get("machdep.xcpm.mode"),
        vectors=vectors.get("state"), vector_sha256=vectors.get("live_sha256"), retired=vectors.get("retired"),
        mach_absolute_time_regressions=data["regressions"], samples=tsc_probe.THREADS*tsc_probe.ROUNDS)

    diag = pick(device("FLMHLpss").get("FLMHDiag"), "step i2c_last_result")
    pad = pick(device("FLMHTouchpad").get("FLMHStats"), "input_frames_sent input_frames_failed decode_fail_frames")
    keyboard = pick(device("FLMHKeyboard").get("FLMHKeyboardStats"), "keyboard_frames unknown_scans recoveries")
    endpoints = {a["direction"]: a for a in data["audio"] or []}
    audio = {k: pick(endpoints.get(k, {}), "sample_hz buffer_frames safety_frames latency_frames")
             for k in ("input", "output")}
    rates = {k: a["sample_hz"] for k, a in audio.items()}
    row("input", diag.get("step") == "streaming" and diag.get("i2c_last_result") == 0
        and pad.get("input_frames_failed") == pad.get("decode_fail_frames") == keyboard.get("unknown_scans") == 0
        and all((a["sample_hz"] or 0) > 0 and (a["buffer_frames"] or 0) > 0
                and a["safety_frames"] is not None and a["safety_frames"] >= 0 for a in audio.values()),
        FLMHDiag=diag, FLMHStats=pad, FLMHKeyboardStats=keyboard, CoreAudio_Hz=rates, CoreAudio=audio)

    io = inventory(data["roots"], report)
    disks = [dict(controller=bool(d["controller"]), **pick(d, "speed width smart_status"))
             for d in io["nvme"]["drives"]]
    wifi = dict(data["wlan"])
    # CoreWLANTypes.h: kCWPHYMode11ax = 6. Link speed alone cannot identify the PHY.
    row("io", wifi.get("phy_mode") == 6 and disks and all(d["controller"] and d["smart_status"] == "Verified"
        and d["speed"] == "16.0 GT/s" and d["width"] == "x4" for d in disks)
        and wifi.get("power") and (wifi.get("tx_mbps") or 0) > 0
        and wifi.get("interface") in {n["interface"] for n in io["wifi"] if n["interface"]}, nvme=disks, wifi=wifi)

    sleep = re.search(r"\bSleepDisabled\s+([01])\b", data["settings"])
    disabled = int(sleep[1]) if sleep else None
    count = len(re.findall(r"\bpid\s+\d+\(caffeinate\)", data["assertions"])) if data["assertions"] else None
    therm = pick(platform.get("FLMHPlatformDiag"), "pkg_temp_c failure acpi_error")
    fans = [platform.get(f"Fan{i}RPM") for i in range(2)]
    fans = [f if tier.bounded(f, 0, 12000) else None for f in fans]
    battery = platform.get("BatteryDeciKelvin")
    backlight = platform.get("KeyboardBacklightLevel")
    row("power", disabled == count == therm.get("failure") == therm.get("acpi_error") == 0
        and tier.bounded(therm.get("pkg_temp_c"), 0, 110) and all(tier.bounded(f,0,12000) for f in fans)
        and tier.bounded(battery, 2331, 3531) and tier.bounded(backlight,0,2),
        **therm, fans_rpm=fans, battery_C=round(battery/10-273.15,2) if tier.bounded(battery, 2331, 3531) else None,
        keyboard_backlight=backlight, SleepDisabled=disabled, caffeinate=count)
    return dict(boot=data.get("boot") or None, pillars=result, errors=data["errors"], apple_reference="未对照")


def compact(name, obs):
    if name == "input":
        hal = " ".join(f"{k}={a['sample_hz']}/{a['buffer_frames']}/{a['safety_frames']}"
                       for k, a in obs["CoreAudio"].items())
        return (f"pad={obs['FLMHDiag'].get('step')} frames={obs['FLMHStats'].get('input_frames_sent')} "
                f"keyboard={obs['FLMHKeyboardStats'].get('keyboard_frames')} "
                f"HAL Hz/buffer/safety {hal}")
    if name == "io":
        disks = [f"{d['smart_status']} {d['speed']} {d['width']}" for d in obs["nvme"]]
        return f"NVMe={disks} Wi-Fi PHY={obs['wifi'].get('phy_mode')} {obs['wifi'].get('interface')} {obs['wifi'].get('tx_mbps')} Mb/s"
    fields = {"display": "pixels refresh_hz bpc unhandled psr2 fbc dmc_ver vbl_miss wd_ban",
              "media": "metal offline_review XeVADriver_advertised",
              "cpu": "P_E_T scheduler vectors mach_absolute_time_regressions",
              "power": "pkg_temp_c fans_rpm battery_C keyboard_backlight SleepDisabled caffeinate"}
    return " ".join(f"{key}={obs.get(key)}" for key in fields[name].split())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args()
    report = evaluate(collect())
    if args.json:
        print(json.dumps(report, ensure_ascii=False, indent=2))
    else:
        print("标尺      状态   本机观测（审查包仅离线） | 待验证，未做白果对照")
        for name, item in report["pillars"].items():
            values = compact(name, item["observed"])
            print(f"{name:8} {item['status']:5} {values} | {item['pending']}")
        if report["errors"]:
            print("读取失败", report["errors"])


if __name__ == "__main__":
    main()
