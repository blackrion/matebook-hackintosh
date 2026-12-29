#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Offline CLI fixtures. Derive the wire keys independently from the kext."""
import json
import os
from pathlib import Path
import plistlib
import re
import subprocess
import sys
import tempfile
import unittest

BASE = Path(__file__).resolve().parents[1]
TOOLS = BASE / "scripts/tier3_blackbox"
BOOT = "078A0F82-81C6-40CE-9D23-F2E2FE00D1FA"
G, F = "XeGraphics", "XeFramebuffer"
EXPECTED = {G + ".kext": "01234567-89AB-CDEF-0123-456789ABCDEF",
            F + ".kext": "ABCDEF01-2345-6789-ABCD-EF0123456789"}


class Blackbox(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        data = Path(temp.name) / "XeTier3 - Data"
        self.root = data / "Users/Shared/tier3-diag"
        self.reports = data / "Library/Logs/DiagnosticReports"
        self.reports.mkdir(parents=True)
        self.preflight = data / "preflight.json"
        self.preflight.write_text(json.dumps({"checks": {"auxkc": {"expected_uuids": EXPECTED}}}))
        header = (BASE / "XeGraphics/hw/Diag.hpp").read_text()
        parts = header.split("struct FrameDiag")
        self.fields = {d: dict.fromkeys(re.findall(r'emit\("(\w+)"', part), 0)
                       for d, part in zip((G, F), parts)}
        self.fields[G].update(step=9, pci_command=6, ggtt_ok=1, irq_mode=2, guc_stage=4,
                              fw_gt0_ok=1, fw_gt1_ok=1, wake_count=3)
        self.fields[F].update(step=9, graphics_bound=1, pipe_active=1, gop_width=2880,
                              gop_height=1920, brightness_1024=512, edid_blocks=2)
        self.boot = self.root / BOOT
        self.last = self.boot / "t45s"
        for path in (self.boot / "t0s", self.boot / "t3s", self.boot / "t15s", self.last):
            path.mkdir(parents=True)
            for probe in "XeGraphics XeFramebuffer GFX0 sw_vers disk kmutil counters log dmesg".split():
                if path.name == "t3s" and probe in ("disk", "sw_vers", "log", "counters"):
                    continue
                (path / (probe + ".status")).write_text("0\n")
            (path / "boottime.txt").write_text("1000")
            (path / "kmutil.txt").write_text("".join(
                f"  77  0 0xffffff 0x12 0x12 org.hacktion.{d} (0.1.0) {EXPECTED[d+'.kext'].lower()} <1 2>\n"
                for d in (G, F)))
            (path / "GFX0.txt").write_text('  | "assigned-addresses" = <101000c240000000000000180000000000000001>\n')
            for d in (G, F):
                (path / (d + ".txt")).write_text(self.render(d))

    def render(self, driver, **changes):
        pairs = ",".join(f'"{k}"={v:#x}' for k, v in dict(self.fields[driver], **changes).items())
        opened = '  |   "XeFBServerOpened" = Yes\n' if driver == F else ""
        return opened + f'  |   "{driver}Diag" = {{{pairs}}}\n'

    def run_cli(self, *args):
        return subprocess.check_output([sys.executable, "-B", BASE / "scripts/parse_tier3_diag.py",
                                        self.root, "--preflight", self.preflight, *args], text=True)

    def report(self):
        return json.loads(self.run_cli("--json"))

    def test_green_and_latest_boot(self):
        older = self.root / EXPECTED[G + ".kext"] / "t15s"
        older.mkdir(parents=True)
        (older / "boottime.txt").write_text("500")
        result = self.report()
        self.assertEqual(result["boot_uuid"], BOOT)
        self.assertEqual(result["issues"], [])
        self.assertIn("UUID 匹配", self.run_cli())
        for sample in result["samples"].values():
            self.assertTrue(sample["pci_d0"])
            self.assertEqual(sample["bar0"], "0x4018000000")
            for d, count in ((G, 44), (F, 54)):
                driver = sample["drivers"][d]
                self.assertTrue(driver["uuid_match"])
                self.assertEqual(len(driver["fields"]), count)
                self.assertEqual(driver["fields"], self.fields[d])

    def test_display_retirement(self):
        (self.last / "XeFramebuffer.txt").write_text(self.render(
            F, display_queued=16, display_retired=16, linear_retired=4))
        (self.last / "dmesg.txt").write_text(
            "XeGFX: pipe performTransaction id=3 planes=0 path=vbl result=0x0\n"
            "XeGFX: pipe done display=1 fence=0 vbl=1 notify=1\n"
            "XeGFX: pipe isTransactionComplete retired\n")
        sample = self.report()["samples"]["t45s"]
        fields = sample["drivers"][F]["fields"]
        self.assertEqual((fields["display_queued"], fields["display_retired"], fields["linear_retired"]),
                         (16, 16, 4))
        self.assertEqual(len(sample["breadcrumbs"]), 3)
        (self.last / "dmesg.txt").write_text("XeGFX: pipe reject id=4 path=reject result=0xe00002c7")
        self.assertIn("显示事务被拒绝", self.report()["summary"])

    def test_online_is_not_server_open(self):
        path = self.last / "XeFramebuffer.txt"
        path.write_text(path.read_text().replace("= Yes", "= No"))
        (self.last / "dmesg.txt").write_text(
            "XeFB: newUserClient type=0\nXeGFX: framebuffer prepare ok=0\n"
            "XeGFX: opened type=4 result=0xe00002c7\n")
        result = self.report()
        self.assertFalse(result["samples"]["t45s"]["server_opened"])
        for text in ("XeFBServerOpened", "prepare", "type=4"):
            self.assertIn(text, result["summary"])

    def test_failed_guc_registers_on_provider(self):
        regs = dict(ggtt_base=0x1810000, ggtt_valid_present=0, ggtt_invalid_high=9401,
                    wopcm_size=0x7f3001, wopcm_offset=0x4001, guc_status=0xf000,
                    media_wopcm_size=0x6f7001, media_wopcm_offset=0x100003, media_guc_status=0x8123,
                    irq_reg=0x190008, irq_value=0x80000000)
        (self.last / (G + ".txt")).unlink()
        with (self.last / "GFX0.txt").open("a") as fp:
            fp.write(self.render(G, step=6, failure=6, guc_stage=3, **regs))
        sample = self.report()["samples"]["t45s"]["drivers"][G]
        self.assertEqual((sample["source"], sample["failure"], sample["missing"]), ("GFX0", "GuC", []))
        output = self.run_cli()
        for key, value in regs.items():
            self.assertEqual(sample["fields"][key], value)
            self.assertIn(f"{key}={value:#x}", output)

    def test_legacy(self):
        with (self.last / "kmutil.txt").open("a") as fp:
            fp.write(f"io.github.driver.IntelXe (0.1.8) {BOOT} <1>\n")
        result = self.report()
        self.assertIn("旧驱动竞争", result["summary"])
        self.assertEqual(result["samples"]["t45s"]["legacy"], ["io.github.driver.IntelXe"])

    def test_gop_stalled_on_provider(self):
        (self.last / "XeFramebuffer.txt").unlink()
        with (self.last / "GFX0.txt").open("a") as fp:
            fp.write(self.render(F, step=3, failure=0))
        result = self.report()
        self.assertIn("XeFramebuffer GOPProbe 最后阶段", result["summary"])
        self.assertEqual(result["samples"]["t45s"]["drivers"][F]["source"], "GFX0")

    def test_raw_gop_on_rejection(self):
        registers = dict(gop_conf=0xc0000000, gop_ddi=0x8a000006, gop_ctl=0x84000008,
                         gop_misc=0x01000000, gop_h=(3249 << 16) | 2879, gop_v=(2047 << 16) | 1919,
                         gop_surf=0xfea00000, gop_live=0xfea00000, gop_stride_raw=0x3a7400b4,
                         gop_size=(1919 << 16) | 2879, gop_pos=0, gop_offset=0,
                         gop_dpa=0x800000, gop_stride=11520)
        (self.last / "XeFramebuffer.txt").unlink()
        for code, label in enumerate(("probe_unstable/bad", "linear", "fixedRefresh",
                                      "present_pte/limit", "live_drift"), 1):
            step = 3 if code <= 3 else 4
            registers["gop_reject_reason"] = code
            (self.last / "GFX0.txt").write_text(self.render(F, step=step, failure=step, **registers))
            result = self.report()
            self.assertIn(f"GOP 拒绝 {code} ({label})", result["summary"])
            sample = result["samples"]["t45s"]["drivers"][F]
            self.assertEqual(sample["failure"], "GOPProbe" if step == 3 else "GGTT")
            self.assertEqual(sample["source"], "GFX0")
            line = self.run_cli().splitlines()[-1]
            for key, value in registers.items():
                self.assertEqual(sample["fields"][key], value)
                self.assertIn(f"{key}={value:#x}", line)

    def test_guc_failure(self):
        (self.last / "XeGraphics.txt").write_text(self.render(G, step=12, failure=6, guc_stage=2))
        result = self.report()
        self.assertIn("XeGraphics GuC 失败", result["summary"])
        self.assertIn("固件", result["summary"])

    def test_crashes(self):
        old = self.reports / "old.panic"
        old.touch()
        os.utime(old, (500, 500))
        for name in ("kernel.panic", "WindowServer-abc.ips", "other.ips"):
            (self.reports / name).touch()
        result = self.report()
        self.assertEqual({Path(p).name for p in result["crashes"]}, {"kernel.panic", "WindowServer-abc.ips"})
        self.assertIn("kernel.panic", result["summary"])

    def test_wrong_uuid_and_incomplete_capture(self):
        path = self.last / "kmutil.txt"
        path.write_text(path.read_text().replace(EXPECTED[G + ".kext"].lower(), BOOT))
        (self.last / "XeFramebuffer.txt").write_text('"XeFramebufferDiag" = {"step"=9,')
        (self.last / "log.status").write_text("124")
        result = self.report()
        self.assertIn("XeGraphics UUID 不匹配", result["summary"])
        self.assertIn("缺 54 项", result["summary"])
        self.assertEqual(result["samples"]["t45s"]["probe_errors"]["log"], "124")

    def test_recovered(self):
        (self.boot / "t15s/XeGraphics.txt").write_text(self.render(G, step=6))
        result = self.report()
        self.assertIn("GuC", result["samples"]["t15s"]["issues"][0])
        self.assertFalse(result["issues"])

    def test_immediate_only(self):
        for name in ("t3s", "t15s", "t45s"):
            (self.boot / name).rename(self.root / name)
        early = self.boot / "t0s"
        (early / "dmesg.txt").write_text("kernel: XeGFX: irq begin\nnoise\nkernel: XeFB: VBL register\n")
        result = self.report()
        self.assertEqual(result["boot_time"], 1000)
        self.assertEqual(list(result["samples"]), ["t0s"])
        first = result["samples"]["t0s"]
        self.assertEqual(first["breadcrumbs"], ["XeGFX: irq begin", "XeFB: VBL register"])
        self.assertTrue(first["drivers"][G]["uuid_match"])
        self.assertIn("t15s", result["summary"])
        self.assertIn("t45s", result["summary"])

    def test_missing_middle_and_partial_first(self):
        (self.boot / "t15s").rename(self.root / "later")
        (self.boot / "t0s/log.status").unlink()
        result = self.report()
        self.assertEqual(list(result["samples"]), ["t0s", "t3s", "t45s"])
        self.assertIn("t15s", result["summary"])
        self.assertIn("t0s", result["summary"])

    def test_early_milestone(self):
        for name in ("t15s", "t45s"):
            (self.boot / name).rename(self.root / name)
        early = self.boot / "t3s"
        (early / "dmesg.txt").write_text("kernel: XeGFX: irq 16 primary=16 frame=0x81\n")
        (early / "kmutil.status").unlink()
        result = self.report()["samples"]["t3s"]
        self.assertEqual(result["probe_errors"], {"kmutil": "缺失"})
        self.assertEqual(result["breadcrumbs"], ["XeGFX: irq 16 primary=16 frame=0x81"])

    def test_schedule(self):
        # Run the collector with fake probes and a clock already past both deadlines.
        trace = subprocess.check_output(["bash", "-c", r"""
            source "$1"
            root=$2
            uuid=$3
            boot=1000
            bounded() {
                case $1 in
                    date) echo 1050 ;;
                    sleep) [[ $2 == 3 ]] && echo sleep3 ;;
                    sync) echo "sync ${out##*/}" ;;
                    mkdir) command mkdir "$2" ;;
                    *) exit 9 ;;
                esac
            }
            capture() {
                # Keep the slow probe pending until t3s has actually started.
                if [[ $out == */t0s && $1 == log ]]; then
                    for ((i=0; i<200; i++)); do
                        [[ -f $root/$uuid/t3s/traced ]] && break
                        /bin/sleep 0.01
                    done
                fi
                echo "${out##*/} $1"
                if [[ $out == */t3s && $1 == dmesg ]]; then touch "$out/traced"; fi
            }
            schedule
        """, "test", TOOLS / "collect_boot_diag.sh", self.root, EXPECTED[G + ".kext"]], text=True)
        lines = trace.splitlines()
        self.assertEqual(lines.count("sleep3"), 1)
        for name in ("t0s", "t3s", "t15s", "t45s"):
            probes = {G, F, "GFX0", "kmutil", "dmesg"}
            if name != "t3s":
                probes.update(("disk", "log", "counters", "sw_vers"))
            self.assertEqual({line for line in lines if line.startswith(name + " ")},
                             {name + " " + probe for probe in probes})
            self.assertEqual(lines.count("sync " + name), 1)
        self.assertLess(lines.index("sleep3"), lines.index("t3s dmesg"))
        self.assertLess(lines.index("t3s dmesg"), lines.index("t0s log"))

    def test_probe_created_parent(self):
        result = subprocess.run(["bash", "-c", r'''
            source "$1"
            root=$2; uuid=$3; boot=1000
            bounded() {
                case $1 in
                    mkdir) command mkdir "$2" 2>/dev/null ;;
                    stat) echo "$owner" ;;
                    date) echo 1050 ;;
                    sleep) : ;;
                    *) return 9 ;;
                esac
            }
            collect() { echo "$1"; }
            owner=501:admin:750
            if schedule; then exit 2; fi
            owner=0:admin:750
            schedule
        ''', "test", TOOLS / "collect_boot_diag.sh", self.root, self.boot.name], capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertCountEqual(result.stdout.splitlines(), ['0', '3', '15', '45'])

    def test_desktop_capture(self):
        for logged_in in (False, True):
            out = self.boot / 'desktop'
            subprocess.run(["bash", "-c", r'''
                source "$1"
                root=$2; uuid=$3; console_uid=$4
                bounded() {
                    case $1 in
                        stat) echo "$console_uid" ;;
                        sleep|sync) : ;;
                        mkdir) command mkdir "$2" ;;
                        pgrep) echo 198 ;;
                        sample) echo "$*"; return 124 ;;
                        ps|ioreg) echo "$*" ;;
                        *) return 9 ;;
                    esac
                }
                desktop
            ''', "test", TOOLS / "collect_boot_diag.sh", self.root, self.boot.name,
                '501' if logged_in else '0'], check=True, timeout=5)
            if not logged_in:
                self.assertFalse(out.exists())
                continue
            self.assertEqual((out/'sample.status').read_text().strip(), '124')
            for phase in ('before','after'):
                for probe in ('cpu','XeGraphics','XeFramebuffer'):
                    self.assertEqual((out/f'{phase}_{probe}.status').read_text().strip(), '0')

    def test_panic_before_daemon(self):
        self.boot.rename(self.root / "incomplete")
        (self.reports / "early.panic").touch()
        result = self.report()
        self.assertIsNone(result["boot_uuid"])
        self.assertIn("early.panic", result["summary"])
        self.assertIn("归属待核对", result["summary"])

    def test_missing_status(self):
        (self.last / "log.status").unlink()
        self.assertIn("采集异常", self.report()["summary"])

    def test_capture_preserves_partial_output(self):
        subprocess.run(["bash", "-c", """
            source "$1"
            out=$2
            capture partial bash -c 'echo before; echo reason >&2; exit 7'
        """, "test", TOOLS / "collect_boot_diag.sh", self.last], check=True, timeout=8)
        for suffix, content in (("txt", "before"), ("err", "reason"), ("status", "7")):
            self.assertEqual((self.last / ("partial." + suffix)).read_text().strip(), content)

    def test_early_trace_sync(self):
        subprocess.run(["bash", "-c", r"""
            source "$1"
            out=$2
            bounded() {
                if [[ $1 == sync ]]; then
                    [[ -s $out/dmesg.status && -s $out/dmesg.txt ]] && echo synced >"$out/flushed"
                else
                    echo "XeGFX: irq begin"
                fi
            }
            capture dmesg dmesg
            out=$3
            capture dmesg dmesg
        """, "test", TOOLS / "collect_boot_diag.sh", self.boot / "t0s", self.boot / "t3s"], check=True)
        for name in ("t0s", "t3s"):
            self.assertEqual((self.boot / name / "flushed").read_text().strip(), "synced")

    def test_templates(self):
        plist = TOOLS / "org.hacktion.tier3diag.plist"
        script = TOOLS / "collect_boot_diag.sh"
        subprocess.run(["bash", "-n", script], check=True)
        subprocess.run(["plutil", "-lint", plist], check=True)
        config = plistlib.loads(plist.read_bytes())
        self.assertTrue(config["RunAtLoad"])
        self.assertEqual(Path(config["ProgramArguments"][-1]).name, script.name)


if __name__ == "__main__":
    unittest.main()
