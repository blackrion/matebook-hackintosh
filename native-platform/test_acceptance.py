# SPDX-License-Identifier: MIT
from copy import deepcopy
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from acceptance.baseline import validate
from acceptance.collect_baseline import Probe, displays, interfaces, kexts, wifi
from acceptance.compare_baselines import compare, window
from acpi.ssdt_audit import graph, parse
from scripts.ledger import ACPI, rules


class Acceptance(unittest.TestCase):
    def setUp(self):
        with tempfile.TemporaryDirectory() as tmp, patch.object(Probe, "run", return_value=""), \
                patch("acceptance.collect_baseline.default_hal", return_value=None):
            self.data = Probe(Path(tmp)).collect("fixture")
        self.data["identity"]["kexts"] = [dict(bundle="com.apple.test", uuid=None)]
        self.data["start"].update(boot="one", vbl_miss=50, vbl_checked=100)
        self.data["end"].update(boot="one", vbl_miss=51, vbl_checked=200)

    def test_response_comparison(self):
        wake = dict(p50_us=10, p95_us=30, roundtrips_s=4000)
        metrics = dict(scheduler="dualq", interactive=wake, background=wake.copy(),
                       storage=dict(write_mib_s=800, read_mib_s=900, p50_us=20, p95_us=50))
        with tempfile.TemporaryDirectory() as tmp, patch.object(Probe, "run", return_value=""), \
                patch("acceptance.collect_baseline.default_hal", return_value=None), \
                patch("acceptance.collect_baseline.response_bench", return_value=metrics) as bench:
            probe = Probe(Path(tmp))
            self.assertNotIn("response_bench", probe.collect("inventory"))
            candidate = probe.collect("response", response=True)
            bench.assert_called_once_with()
        reference = deepcopy(candidate)
        metrics["background"]["p95_us"] += 5
        self.assertEqual(compare(reference, candidate, "mac")["changes"][0]["path"],
                         "$.response_bench.background.p95_us")
        metrics["storage"]["p50_us"] = float("nan")
        with self.assertRaises(ValueError):
            validate(candidate)

    def test_schema(self):
        validate(self.data)
        for change in (dict(schema_version=2), dict(extra=1), dict(start={}),
                       dict(end=dict(self.data["end"], vbl_miss=True))):
            with self.assertRaises(ValueError):
                validate(dict(self.data, **change))

    def test_self(self):
        report = compare(self.data, deepcopy(self.data))
        self.assertEqual((report["changes"], report["regressions"]), ([], []))

    def test_missing_mac(self):
        with tempfile.TemporaryDirectory() as tmp, patch.object(Probe, "run", return_value="") as run, \
                patch("acceptance.collect_baseline.default_hal", return_value=None):
            mac = Probe(Path(tmp)).collect("inventory")
            self.assertFalse(any("./hacktion" in call.args for call in run.call_args_list))
        result = compare(mac, self.data, "mac")
        self.assertIn(dict(path="window.vbl_miss", status="MISSING_REFERENCE"), result["missing"])
        self.assertFalse(result["same_build"])

    def test_regressions(self):
        candidate = deepcopy(self.data)
        candidate["end"]["vbl_miss"] += 1
        candidate["identity"]["kexts"].append(dict(bundle="com.nullmoth.NMXAccel", uuid=None))
        self.assertCountEqual(compare(self.data, candidate)["regressions"],
                              ["vbl_miss", "com.nullmoth.NMXAccel"])

    def test_mac_inventory_is_not_ab(self):
        candidate = deepcopy(self.data)
        candidate["identity"]["kexts"].append(dict(bundle="com.nullmoth.NMXAccel", uuid=None))
        result = compare(self.data, candidate, "mac")
        self.assertEqual(result["added_kexts"], ["com.nullmoth.NMXAccel"])
        self.assertEqual(result["regressions"], [])

    def test_reset_and_reboot(self):
        self.data["end"]["vbl_miss"] = 0
        self.assertNotIn("miss_fraction", window(self.data))
        self.data["end"]["boot"] = "two"
        self.assertEqual(window(self.data), {})

    def test_system_fields(self):
        self.assertEqual(interfaces("en4: up\n\tmedia: autoselect (2.5Gbase-T)\n")[0]["mbps"], 2500)
        self.assertEqual(wifi({"SPAirPortDataType": [{"spairport_airport_interfaces": [
            {"spairport_current_network_information": {"spairport_network_rate": 866}}]}]}), 866)
        self.assertIsNone(displays({"SPDisplaysDataType": [{"spdisplays_ndrvs": [
            {"spdisplays_resolution": "1920 x 1080"}]}]})[0]["refresh_hz"])
        uuid = "00000000-1111-2222-3333-444444444444"
        self.assertEqual(kexts("1 1 0 0 0 com.apple.foo (1) " + uuid)[0]["uuid"], uuid)

    def test_unprivileged_parser(self):
        def inspect(*args, **kwargs):
            self.assertIn("/usr/sbin/sysctl", args[-1])
            self.assertNotIn("collect_counters", args[-1])
            self.assertNotIn("sudo", args[-1])
            return "{}"
        with patch.object(Probe, "run", side_effect=inspect):
            self.assertEqual(Probe().counters(), "{}")


class Namespace(unittest.TestCase):
    def test_board_graph(self):
        tables = {key: parse((ACPI / key).read_text()) for key in rules() if key.endswith(".dsl")}
        edges, duplicates = graph(tables)
        self.assertEqual(duplicates, {})
        self.assertCountEqual(edges, [dict(consumer="ssdt/SSDT-BTMP.dsl", provider="ssdt/SSDT-BAT0.dsl",
                                           symbol="_SB_.PC00.LPCB.HWEC." + name)
                                      for name in ("ECRB", "EPW8")])
        self.assertEqual(sum(len(t["wake_and_dsm"]) for t in tables.values()), 6)

    def test_external_is_not_provider(self):
        source = r'External (_SB_.LID_, DeviceObj) Scope (\_SB.LID) { Method (_PRW, 0) {} }'
        a = parse(source + ' // Device (FAKE) {}\n /* _OSI ("Darwin") */')
        b = parse(r'External (_SB_.LID_, DeviceObj)')
        self.assertEqual(a["definitions"], {"_SB_.LID_._PRW": "Method"})
        self.assertFalse(a["osi"])
        self.assertEqual(graph({"a": a, "b": b}), ([], {}))
