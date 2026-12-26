"""Exercise live refresh and immutable replay independently of hardware."""
from pathlib import Path
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]/"tools/perf-suite"))
import baseline
import native_mac_gate
import smc_snapshot as smc
import ui_smoothness_6layer as ui


def raw(age, state="valid", value=5000):
    return f"vsmc=1 p_pkg={value}mW p_pkg_state={state} p_pkg_age_ms={age}"


def fetch(*records, budget=2):
    now = 0
    reads = []
    def sleep(d):
        nonlocal now
        now += d
    def read(timeout):
        assert 0 < timeout <= min(.5, budget-now)
        reads.append(now)
        return records[min(len(reads), len(records))-1]
    result, timing = smc.fresh_snapshot(("p_pkg",), reader=read, clock=lambda: now,
                                         sleep=sleep, budget=budget)
    return result, timing


class SmcSnapshot(unittest.TestCase):
    def test_age_and_hardware_errors(self):
        self.assertEqual(fetch(raw(2000), raw(1))[0], raw(2000))
        self.assertEqual(fetch(raw(2001), raw(1))[0], raw(1))
        for first in (None, raw(0, "hw_read_failed", -1), raw(5, value=-1),
                      raw(1)+" vsmc=1", raw(1)+" p_pkg=4000mW"):
            self.assertEqual(fetch(first, raw(2))[1]["reads"], 1)
            self.assertFalse(ui.evaluate({"raw":{"flmhpm.smc":first}})["smc_valid"])

    def test_wake_and_baseline(self):
        first = raw(22000, "stale", -1)
        last, meta = fetch(first, raw(22100, "rapl_baseline_pending", -1), raw(55))
        self.assertEqual(last, raw(55))
        self.assertEqual(meta, dict(reads=3, elapsed_ms=200.0,
                                    initial={"p_pkg":dict(state="stale", age_ms=22000)}))
        failed, meta = fetch(first, budget=.32)
        self.assertLessEqual(meta["elapsed_ms"],320)
        self.assertEqual(smc.smc_domains({"flmhpm.smc":failed})["p_pkg"]["status"],"failed")
        self.assertEqual(fetch(first,budget=0)[1]["reads"],0)

    def test_replay_never_reprobes(self):
        with patch.object(ui, "fresh_snapshot", side_effect=AssertionError):
            self.assertEqual(ui.evaluate({"raw":{"flmhpm.smc":raw(2001)}})["checks"]["layers"]["io"]["status"], "FAIL")
        with patch.object(native_mac_gate, "fresh_snapshot", return_value=(raw(2001), {})):
            self.assertEqual(native_mac_gate.smc()[0], "FAIL")

    def test_live_age_is_derived_from_seven_domains(self):
        from test_suite import sample
        data = sample()
        good = data["raw"]["flmhpm.smc"].replace("fan1_age_ms=2", "fan1_age_ms=2000")
        battery = " battery_dk=-1 battery_dk_state=stale battery_dk_age_ms=50000"

        def capture(text):
            with patch.object(ui, "sysctl", return_value=None), \
                    patch.object(ui, "fresh_snapshot", return_value=(text, {"reads": 2})), \
                    patch.object(ui, "collect_system_cts", return_value={}):
                live = ui.live(quick=True)
            self.assertEqual(live["smc_refresh"]["reads"], 2)
            result = ui.evaluate(dict(data, raw=live["raw"], age_ms=live["age_ms"]))
            return live["age_ms"], result["checks"]["layers"]["io"]["status"]

        for suffix in ("", " age_ms=0", " age_ms=99999", battery, battery + " age_ms=1"):
            self.assertEqual(capture(good + suffix), (2000, "PASS"))
        late = good.replace("fan1_age_ms=2000", "fan1_age_ms=2001")
        self.assertEqual(capture(late + " age_ms=0"), (2001, "FAIL"))
        for bad in ("", "vsmc=1 age_ms=1", good.replace("fan1_age_ms=2000", ""),
                    good + " fan1_age_ms=1", good.replace("fan1_age_ms=2000", "fan1_age_ms=bad")):
            self.assertEqual(capture(bad), (None, "UNVERIFIED"))
        self.assertEqual(capture(good.replace("fan1_state=valid", "fan1_state=hw_read_failed"))[1], "FAIL")

    def test_refresh_keeps_the_final_snapshot_together(self):
        from test_suite import sample
        good = sample()["raw"]["flmhpm.smc"]
        first = good.replace("p_ia_age_ms=2", "p_ia_age_ms=3000")
        with patch.object(smc.time, "sleep") as delay:
            read = iter([first, good + " battery_dk_state=stale battery_dk_age_ms=70000"])
            snapshot, info = smc.fresh_snapshot(reader=lambda _: next(read), sleep=delay)
        self.assertEqual(info["reads"], 2)
        self.assertEqual(info["initial"]["p_ia"]["age_ms"], 3000)
        self.assertEqual(smc.oldest_age_ms({"flmhpm.smc": snapshot}), 2)
        self.assertIsNone(smc.oldest_age_ms(None))

    def test_power_cache_deduplicated(self):
        now = 0
        def advance(seconds):
            nonlocal now
            now += seconds
        readings = [(s, {"reads": 1}) for s in (raw(1),raw(1),raw(1002),raw(7,value=10000))]
        with patch.object(smc, "fresh_snapshot", side_effect=readings), \
                patch.object(baseline, "query", return_value=None), \
                patch.object(baseline.time, "sleep", side_effect=advance), \
                patch.object(baseline.time, "monotonic", side_effect=lambda: now):
            data = baseline.observe(3)
        self.assertTrue(data["package_samples"][1]["repeated"])
        self.assertEqual(data["distinct_readings"],2)
        self.assertEqual(data["median_package_mw"],7500)


if __name__ == "__main__":
    unittest.main()
