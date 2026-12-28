# SPDX-License-Identifier: MIT
"""Check FLMH B tables against a fixed post-rename firmware interface."""
import json
from pathlib import Path
import shutil
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from acpi.ssdt_audit import ACPI, compile_table, graph, parse, rules

LPCB = "_SB_.PC00.LPCB"
EC = LPCB + ".HWEC"
BAT = EC + ".BAT0"
TP = "_SB_.PC00.I2C0.TPDX"
# External declarations are requirements, never providers. Pin names AND types.
FIRMWARE = {
    **{s: "DeviceObj" for s in ("_SB_", "_SB_.AC0_", LPCB, EC, BAT, LPCB+".PS2K", "_SB_.PC00.I2C0")},
    EC+".ECAV": "IntObj", BAT+".DVOT": "IntObj",
    **{s: "MethodObj" for s in ("_SB_.AC0_.XPSR", EC+".XLID", LPCB+".PS2K.XSTA",
                               BAT+".XSTA", BAT+".XBIX", BAT+".XBST")},
}
REQUIRED = {
    "BAT0": [EC+".LIDV", "_SB_.AC0_._PSR", BAT+"._BIX", BAT+"._BST", BAT+"._STA"],
    "EC-USBX": ["_SB_.USBX._DSM", "_SB_.USBX._STA", LPCB+".EC__._STA"],
    "PS2VIS": [LPCB+".PS2K._STA"],
    "TPDX": [TP+"._STA", TP+"._CRS", TP+"._DSM"],
}
ROLLBACK = {
    "FTSC-OFF": "触屏恢复枚举可能争用总线。复核原 FTSC 屏蔽条件。",
    "DEEPIDLE": "空闲声明改变。恢复原待机实验组合并复测恢复。",
    "LID-PRW0": "开盖源可能改变。恢复原 PRW0，保持 LIDWAKE 基线不变。",
    "LIDWAKE": "开盖唤醒路径改变。恢复原 LIDWAKE，保持 LID-PRW0 基线不变。",
    "PWRB-PRW0": "按键唤醒源改变。恢复原 PWRB 唤醒配置。",
    "BTMP": "电池温度可能缺失。先确认 BAT0，再恢复 BTMP。",
    "PLUG-ALT": "XCPM 绑定可能改变。复核原处理器插件声明及拓扑。",
    "RTCAWAC": "时钟选择可能改变。复核原 RTC/AWAC 组合与冷启动时间。",
}


def verify(tables):
    kept = {k: v for k, v in tables.items() if v["group"] == "B"}
    removed = {k: v for k, v in tables.items() if v["group"] == "C"}
    edges, duplicates = graph(kept)
    retired = {s for t in removed.values() for s in t["definitions"]}
    errors = []
    if set(kept) != set(REQUIRED) or set(removed) != set(ROLLBACK) or len(tables) != 12:
        errors.append("unexpected table inventory")
    for name, t in kept.items():
        if t["iasl"]["status"] != "PASS":
            errors.append(name+": compile failed or unavailable")
        for s in t["outside_set"]:
            if s in retired or s not in FIRMWARE or t["external"].get(s) != FIRMWARE[s]:
                errors.append(name+": unresolved or incompatible "+s)
        for s in REQUIRED.get(name, []):
            if t["definitions"].get(s) != "Method":
                errors.append(name+": missing method "+s)
        t["devices_and_methods"] = {s: k for s, k in t["definitions"].items() if k in ("Device", "Method")}
    declared = {s for t in kept.values() for s in t["external"]}
    if declared != FIRMWARE.keys():
        errors.append("firmware interface changed")
    if duplicates:
        errors.append("duplicate definitions")
    return dict(valid=not errors, errors=errors, kept=kept, duplicates=duplicates, edges=edges,
                firmware_required=FIRMWARE, firmware_verified=False,
                backlight="No backlight provider in these four tables",
                removed={n: dict(path=t["path"], impact_and_rollback=ROLLBACK.get(n),
                                 check=rules()[t["path"]][1]) for n, t in removed.items()})


def audit():
    mapping = rules()
    compiler = shutil.which("iasl")
    tables = {}
    for p in sorted(ACPI.rglob("SSDT-*.dsl")):
        key = p.relative_to(ACPI).as_posix()
        group = mapping.get(key, ("?",))[0]
        name = p.stem[5:]
        if name in tables:
            raise ValueError("duplicate table "+name)
        tables[name] = dict(parse(p.read_text()), path=key, group=group)
        if group == "B":
            tables[name]["iasl"] = compile_table(compiler, p)
    return verify(tables)


if __name__ == "__main__":
    report = audit()
    print(json.dumps(report, ensure_ascii=False, indent=2))
    sys.exit(int(not report["valid"]))
