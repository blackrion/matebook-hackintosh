# SPDX-License-Identifier: MIT
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from acceptance.baseline import SCHEMA, validate
from scripts.verify_native_all import stage, step
from power.power_audit import CLASS, NAME, CHILDREN

sys.path.insert(0, str(Path(__file__).parent/"io"))
from io_probe import inventory


class ProbeTests(unittest.TestCase):
    def test_silent_binary(self):
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp)/"bench"
            subprocess.run(["/usr/bin/clang", "-std=c11", "-Wall", "-Wextra", "-Werror",
                            Path(__file__).parent/"audio/audio_bench.c", "-framework", "CoreAudio",
                            "-framework", "CoreFoundation", "-o", binary], check=True, timeout=30)
            # Allow the same cold toolchain startup time as clang on hosted macOS runners.
            symbols = subprocess.check_output(["/usr/bin/nm", "-u", binary], text=True, timeout=30)
            allowed = {"_AudioConvertHostTimeToNanos", "_AudioDeviceGetCurrentTime",
                       "_AudioGetCurrentHostTime", "_AudioObjectAddPropertyListener",
                       "_AudioObjectGetPropertyData", "_AudioObjectGetPropertyDataSize",
                       "_AudioObjectRemovePropertyListener"}
            self.assertEqual({s.strip() for s in symbols.splitlines() if s.strip().startswith("_Audio")},
                             allowed)

    def test_audio_schema(self):
        direction = dict(safety_frames=45, latency_frames=16, stream_latency_frames=[0, None])
        device = dict(id=2, name='a"b', sample_hz=44100, buffer_frames=512,
                      input=direction, output=direction, listener_status=0, overload_events=0,
                      running_any=1, clock_status=0, clock_samples=30, clock_seconds=3, drift_ppm=-5.2)
        rule = SCHEMA["$defs"]["audio_bench"]
        data = dict(window_s=3, devices=[device])
        validate(data, rule)
        device.update(running_any=0, clock_status=None, clock_samples=0, clock_seconds=0,
                      drift_ppm=None, listener_status=-1, overload_events=None)
        validate(data, rule)
        for bad in (dict(clock_samples=True), dict(drift_ppm=float("nan")),
                    dict(input=dict(direction, stream_latency_frames=["0"])), dict(unknown=1)):
            with self.assertRaises(ValueError):
                validate(dict(data, devices=[dict(device, **bad)]), rule)

    def test_registry_sources(self):
        root = {CLASS: "AirportItlwm", "CFBundleIdentifier": "org.test", "IOLinkSpeed": 54000000,
                CHILDREN: [{NAME: "en0"}]}
        nic = {"_name": "en0", "spairport_current_network_information": {"spairport_network_rate": 2401}}
        result = inventory(root, {"SPAirPortDataType": [{"spairport_airport_interfaces": [nic]}]},
                           "hw_level=0 last_error=0")
        self.assertEqual(result["wifi"][0]["tx_mbps"], 2401)
        self.assertEqual(result["wifi"][0]["driver"]["origin"], "third-party")
        self.assertEqual(result["keyboard_backlight"]["hw_level"], 0)
        self.assertIsNone(inventory([root], {})["wifi"][0]["tx_mbps"])
        self.assertIsNone(result["ambient_light"]["lux"])
        self.assertIsNone(result["bluetooth"]["negotiated_mbps"])
        json.dumps(result)

    def test_drive_identity(self):
        controller = {CLASS: "IONVMeController", "CFBundleIdentifier": "com.apple.iokit.IONVMeFamily",
                      "Model Number": "test"}
        disk = dict(device_model="test", spnvme_linkspeed="16.0 GT/s", spnvme_linkwidth="x4")
        report = {"SPNVMeDataType": [{"_items": [disk]}]}
        row = inventory([controller], report)["nvme"]["drives"][0]
        self.assertEqual(row["generation"], 4)
        self.assertFalse(row["smart_exposed"])
        self.assertEqual(row["controller"]["origin"], "Apple")
        row = inventory([controller, controller], report)["nvme"]["drives"][0]
        self.assertIsNone(row["controller"])

    def test_optional_stage(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)
            self.assertEqual(stage("metal", path)["status"], "not_staged_in_tmp")
            root = path/"native-metal-usb-stage"
            root.mkdir(mode=0o700)
            payload = root/"test"
            payload.write_bytes(b"demo")
            (root/"SHA256SUMS").write_text(hashlib.sha256(b"demo").hexdigest()+"  ./test\n")
            self.assertEqual(stage("metal", path)["status"], "verified")
            payload.write_bytes(b"changed")
            with self.assertRaises(ValueError):
                stage("metal", path)
            payload.unlink()
            payload.symlink_to(root/"SHA256SUMS")
            with self.assertRaises(ValueError):
                stage("metal", path)

    def test_timeout(self):
        self.assertEqual(step(["/bin/sleep", "5"], 0.1)["status"], "timeout")
        self.assertEqual(step(["/usr/bin/false"], 2)["status"], "failed")
