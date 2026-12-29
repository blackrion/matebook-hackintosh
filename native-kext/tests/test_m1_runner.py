# SPDX-License-Identifier: MIT
"""Exercise the deployed Bash runner with no real IOKit or GPU access."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

RUNNER = Path(__file__).resolve().parents[1] / 'scripts/tier3_blackbox/run_m1_once.sh'
UUID = '11111111-2222-3333-4444-555555555555'
STAGES = ['handshake', 'mi', 'copy', 'compute', 'render', 'mtl_device',
          'mtl_blit', 'mtl_compute', 'mtl_render', 'mtl_iosurface']
GOOD = '''"XeGraphicsDiag" = {"step"=9,"failure"=0,"contexts_banned"=0,"contexts_quarantined"=0,"compositor_faults"=0,"context_timeouts"=0}
"XeCounters" = {"dispatch_faults"=0,"missed_irq"=0,"banned_clients"=0,"reset"=0,"hang"=0}'''
MOCKS = r'''
sysctl() { echo 11111111-2222-3333-4444-555555555555; }
sleep() { :; }
sync() { :; }
log() { :; }
dmesg() { :; }
kmutil() { echo org.hacktion.XeGraphics; echo org.hacktion.XeFramebuffer; }
ioreg() {
    if [[ $CASE == offline ]]; then echo unavailable
    elif [[ $CASE == fault && -f 03_copy.rc ]]; then echo "$BAD"
    else echo "$GOOD"; fi
}
sudo() {
    [[ $1 == -n && $2 == -u && $3 == xe && $4 == /usr/bin/perl ]] || return 125
    if [[ $name == mtl_* ]]; then
        [[ $* == *'XE_MTL_LIVE=1 /usr/local/bin/xe_metal_live_probe --stage '* ]] || return 125
    else
        [[ $* == *"xe_m1_live_probe --stage=$name" ]] || return 125
    fi
    echo "$name" >> calls
    if [[ $CASE == "$name" ]]; then return 42; fi
    if [[ $CASE == empty && $name == mi ]]; then return 0; fi
    if [[ $name == mtl_* ]]; then echo "stage=${name#mtl_} 0.500ms status=PASS registryID=1"
    else echo "$name PASS"; fi
}
'''


class RunnerTests(unittest.TestCase):
    def check_case(self, case, rc, expected):
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            runner = Path(os.environ.get('M1_RUNNER_UNDER_TEST', RUNNER)).read_text()
            self.assertEqual(runner.count('base=/Users/Shared/tier3-diag'), 1)
            runner = runner.replace('base=/Users/Shared/tier3-diag', 'base=$TMPBASE')
            runner = runner.replace('uuid=$(sysctl', MOCKS + '\nuuid=$(sysctl')
            runner = runner.replace('/Library/Preferences/org.hacktion.xemtl.enable', 'unused-test-flag')
            env = dict(TMPBASE=tmp, CASE=case, GOOD=GOOD, BAD=GOOD.replace('"hang"=0', '"hang"=1'))
            if os.environ.get('M1_IOREG_OK'):
                env['GOOD'] = Path(os.environ['M1_IOREG_OK']).read_text()
                env['BAD'] = Path(os.environ['M1_IOREG_FAULT']).read_text()
            def run():
                return subprocess.run(['/bin/bash'], input=runner, env=env, text=True,
                                      capture_output=True, timeout=10)
            result = run()
            self.assertEqual(result.returncode, rc, result.stderr)
            out = base / UUID / 'm1_probe'
            calls = out / 'calls'
            self.assertEqual(calls.read_text().splitlines() if calls.exists() else [], expected)
            self.assertIn(f'rc={rc} ', (out / 'DONE.txt').read_text())
            self.assertTrue((out / '93_XeGraphics.txt').exists())
            self.assertEqual(run().returncode, 73)
            self.assertEqual(len(list(out.glob('*.start'))), len(expected))

    def test_each_failed_stage_stops(self):
        for i, stage in enumerate(STAGES):
            with self.subTest(stage=stage):
                self.check_case(stage, 42, STAGES[:i+1])

    def test_missing_readiness(self):
        self.check_case('offline', 75, [])

    def test_success_exit_without_evidence(self):
        self.check_case('empty', 65, STAGES[:2])

    def test_counter_fault_overrides_success(self):
        self.check_case('fault', 75, STAGES[:3])

    def test_full_sequence(self):
        self.check_case('ok', 0, STAGES)


if __name__ == '__main__':
    unittest.main()
