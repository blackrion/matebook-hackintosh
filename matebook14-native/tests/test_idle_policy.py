"""Exercise policy transactions exclusively with synthetic processes."""
from contextlib import redirect_stderr
from dataclasses import replace
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools/perf-suite"))
import idle_governor as gov
import idle_policy as ip

HELPER = "/Applications/Tools.app/Contents/Helpers/background agent"


class FakeDarwin:
    def __init__(self):
        self.uid = os.getuid() or 501
        self.procs = {pid: (ip.Identity(pid, self.uid, pid * 1000000, HELPER), flags)
                      for pid, flags in ((210001, 0), (210002, 0), (210003, ip.EXT_BG),
                                         (210004, ip.DARWIN_BG), (210005, ip.APPLICATION))}
        self.procs[210006] = (ip.Identity(210006, self.uid + 1, 20, HELPER), 0)
        self.procs[210007] = (ip.Identity(210007, self.uid, 30, HELPER + " 2"), 0)
        self.procs[210008] = (ip.Identity(210008, self.uid, 40, HELPER), ip.SYSTEM)
        self.procs[210009] = (ip.Identity(210009, self.uid, 50, HELPER), ip.EXITING)
        self.calls = []
        self.fail = set()
        self.no_effect = set()

    def pids(self):
        return list(self.procs)

    def inspect(self, pid):
        return self.procs.get(pid)

    def change(self, pid, background):
        self.calls.append((pid, background))
        if (pid, background) in self.fail:
            raise subprocess.CalledProcessError(1, ["mock-taskpolicy"])
        if (pid, background) in self.no_effect:
            return
        ident, flags = self.procs[pid]
        self.procs[pid] = (ident, flags | ip.EXT_BG if background else flags & ~ip.EXT_BG)


class Transactions(unittest.TestCase):
    def setUp(self):
        self.api = FakeDarwin()
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.state = Path(self.tmp.name) / "private"
        self.journal = self.state / "policy.json"
        # Simulate ownership in root-run CI without granting root policy access.
        if os.getuid() == 0:
            orig = os.fstat
            lstat = Path.lstat

            def owned(s):
                values = list(s)
                values[4] = self.api.uid
                return os.stat_result(values)

            for mock in (patch.object(ip.os, "fstat", side_effect=lambda fd: owned(orig(fd))),
                         patch.object(ip.Path, "lstat", lambda p: owned(lstat(p)))):
                mock.start()
                self.addCleanup(mock.stop)

    def policy(self, boot="boot-A"):
        return ip.Policy(self.api, self.state, boot)

    def test_strict_paths_and_pid_filter(self):
        with self.policy() as policy:
            for path in ("", "relative-agent", "/usr/bin/ssh", "/System/Library/a",
                         "/usr/local/bin/python3.13", "/opt/homebrew/bin/node",
                         "/Applications/com.apple.Helper", "/Applications/../bin/helper",
                         "/Applications/WindowServer", "/Applications/coreaudiod",
                         "/Applications/launchd", "/Applications/*"):
                with self.subTest(path=path), self.assertRaises(ValueError):
                    policy.clamp([path], [])
            for pids in ([1], [-100], [0], [2**32 + 1]):
                with self.assertRaises(ValueError):
                    policy.clamp([HELPER], pids)
            with self.assertRaises(RuntimeError):
                policy.clamp([HELPER], [210007])
            self.assertEqual(self.api.calls, [])
            self.assertEqual(policy.clamp([HELPER], [210002]), [210002])
            self.assertEqual(self.api.calls, [(210002, True)])

    def test_only_new_changes_and_idempotent_restore(self):
        with self.policy() as policy:
            self.assertEqual(policy.clamp([HELPER], []), [210001, 210002])
            self.assertTrue(policy.verified())
            self.assertEqual(self.journal.stat().st_mode & 0o777, 0o600)
            self.assertEqual(self.state.stat().st_mode & 0o777, 0o700)
        with self.policy() as policy:
            with self.assertRaises(RuntimeError):
                policy.clamp([HELPER], [])
            self.assertEqual(policy.restore()["restored"], [210002, 210001])
            self.assertEqual(policy.restore(), dict(restored=[], expired=[]))
        self.assertFalse(self.journal.exists())
        self.assertEqual(self.api.calls, [(210001, True), (210002, True), (210002, False), (210001, False)])
        self.assertEqual(self.api.procs[210003][1], ip.EXT_BG)

    def test_cross_boot_or_reused_pid_never_promoted(self):
        with self.policy() as policy:
            policy.clamp([HELPER], [])
        a, flags = self.api.procs[210001]
        self.api.procs[210001] = replace(a, start_us=a.start_us + 1), flags
        b, flags = self.api.procs[210002]
        self.api.procs[210002] = replace(b, path=HELPER + " 2"), flags
        with self.policy() as policy:
            self.assertEqual(policy.restore()["expired"], [210002, 210001])
        self.api.procs[210001] = a, 0
        with self.policy() as policy:
            policy.clamp([HELPER], [210001])
        with self.policy("boot-B") as policy:
            self.assertEqual(policy.restore()["restored"], [])
        self.assertTrue(all(bg for _, bg in self.api.calls))

    def test_failed_second_clamp_rolls_back_first(self):
        self.api.fail.add((210002, True))
        with self.policy() as policy, self.assertRaises(subprocess.CalledProcessError):
            policy.clamp([HELPER], [])
        self.assertFalse(self.journal.exists())
        self.assertEqual(self.api.calls, [(210001, True), (210002, True), (210001, False)])
        self.assertEqual(self.api.procs[210001][1], 0)

    def test_verification_failure_and_partial_restore(self):
        self.api.no_effect.add((210002, True))
        with self.policy() as policy, self.assertRaises(RuntimeError):
            policy.clamp([HELPER], [])
        self.assertFalse(self.journal.exists())
        self.api.no_effect.clear()
        self.api.no_effect.add((210001, False))
        with self.policy() as policy:
            policy.clamp([HELPER], [])
            with self.assertRaisesRegex(RuntimeError, "retry"):
                policy.restore()
        self.assertEqual([p["pid"] for p in json.loads(self.journal.read_text())["entries"]], [210001])
        self.api.no_effect.clear()
        with self.policy() as policy:
            self.assertEqual(policy.restore()["restored"], [210001])

    def test_revalidate_before_clamp(self):
        original = self.api.inspect
        calls = []

        def replaced(pid):
            calls.append(pid)
            key, flags = original(pid)
            return (key, flags) if len(calls) == 1 else (replace(key, start_us=2), flags)

        with self.policy() as policy, patch.object(self.api, "inspect", side_effect=replaced):
            with self.assertRaisesRegex(RuntimeError, "changed"):
                policy.clamp([HELPER], [210001])
        self.assertFalse(self.journal.exists())
        self.assertEqual(self.api.calls, [])

    def test_private_state_no_symlinks_or_concurrent_writer(self):
        with self.policy():
            with self.assertRaises(BlockingIOError), self.policy():
                pass
        link_target = Path(self.tmp.name) / "untouched"
        link_target.write_text("keep")
        self.journal.symlink_to(link_target)
        with self.assertRaises(OSError), self.policy():
            pass
        self.assertEqual(link_target.read_text(), "keep")
        self.journal.unlink()
        self.state.chmod(0o755)
        with self.assertRaises(PermissionError), self.policy():
            pass
        self.assertFalse(self.api.calls)

    def test_tampered_journal_cannot_target_critical_process(self):
        with self.policy() as policy:
            policy.clamp([HELPER], [210001])
        state = json.loads(self.journal.read_text())
        state["entries"][0]["path"] = "/Applications/WindowServer"
        self.journal.write_text(json.dumps(state))
        with self.assertRaises(ValueError), self.policy():
            pass
        self.assertEqual(self.api.calls, [(210001, True)])

    def test_measured_clamp_restored_on_interrupt_and_expiry(self):
        a = dict(epoch=2, tsc_hz=10, pc_pct={"pc2": 0}, p_cc7_pct={"0/13": 0}, package_w=9)
        def interrupt(_):
            raise KeyboardInterrupt()

        with self.policy() as policy, self.assertRaises(KeyboardInterrupt):
            gov.measure(self.api, 3, 1, policy=policy, allow=[HELPER], pids=[210001],
                        sampler=lambda *_: a, wait=interrupt)
        self.assertEqual(self.api.procs[210001][1], 0)
        self.assertFalse(self.journal.exists())
        with self.policy() as policy:
            result = gov.measure(self.api, 3, 1, policy=policy, allow=[HELPER], pids=[210001],
                                 sampler=lambda *_: a, wait=lambda _: self.api.procs.pop(210001))
        self.assertFalse(result["b_minus_a"]["policy_verified"])
        self.assertFalse(result["b_minus_a"]["complete"])
        self.assertEqual(result["restore"]["expired"], [210001])

    def test_invocation_and_no_implicit_write(self):
        with patch.object(ip.subprocess, "run") as run:
            ip.Darwin.change(210001, True)
            ip.Darwin.change(210001, False)
            self.assertEqual([c.args[0] for c in run.call_args_list],
                             [["/usr/sbin/taskpolicy", f, "-p", "210001"] for f in ("-b", "-B")])
        with patch.object(gov, "Darwin") as api, redirect_stderr(io.StringIO()):
            for args in (["--clamp-bg"], ["--allow", HELPER], ["--clamp-bg", "--restore"],
                         ["measure", "--restore"], ["--clamp-bg", "--allow", HELPER, "--powermetrics", "p"]):
                with self.assertRaises(SystemExit):
                    gov.main(args)
            api.assert_not_called()


if __name__ == "__main__":
    unittest.main()
