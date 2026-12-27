import hashlib, json, plistlib, struct, subprocess, sys, tempfile, unittest
from pathlib import Path

root = Path(__file__).resolve().parents[1]
board = root / "board/flmh-2024"
sys.path[:0] = map(str, [root / "tools", board / "acpi", board / "opencore", root / "tools/perf-suite"])
import check_dsdt as dsdt
import drift
from build_acpi import madt, IDS
from gen_efi_config import compose, GUID
from ui_smoothness_6layer import evaluate, report, SMC_DOMAINS
from scheduler_qos_bench import placement_delta


def oem(ids, tail=b""):
    data = bytearray(b"APIC" + bytes(40))
    data[16:19] = b"MTL"
    for i in ids:
        data += struct.pack("<BBHIII", 9, 16, 0, i, 1, i)
    data += struct.pack("<BBHIB3s", 10, 12, 0x000D, 0xFFFFFFFF, 1, bytes(3))
    # Keep malformed subtable tests inside the exact OpenCore delete envelope.
    remaining = 856 - len(data) - len(tail)
    if remaining % 2:
        tail += b"\0"
        remaining -= 1
    while remaining % 8:
        data += bytes([2, 10]) + bytes(8)
        remaining -= 10
    data += (bytes([3, 8]) + bytes(6)) * (remaining // 8) + tail
    struct.pack_into("<I", data, 4, len(data))
    data[9] = -sum(data) % 256
    return data


def drag(good=3600, flips=3600, start=1, epoch=7, flip_start=None):
    if flip_start is None:
        flip_start = start

    def snap(n, f, g):
        return {
            "intelxefb_frame_trace_summary": (
                f"pipe=0 epoch={epoch} scan_n={n} scan_dhw1={max(n-1, 0)} "
                f"flip_n={f} flip_dhw1={g} flip_dhw2={max(f-1, 0)-g} "
                f"flip_dhw_gt2=0 tile4_n={f} dpt_n={f}"
            ),
            "intelxefb_tile4_stats": (
                "dpt_enabled=1 fault_fallback=0 underruns=0 plane_faults=0 ats_faults=0"
            ),
            "intelxe.surfvram_stats": "surfvram 2 (budget 1024 MB)",
            "nmxaccel_vbl_miss": 5,
        }

    return dict(
        run_id="test",
        schema=1,
        clock="CADisplayLink",
        target_hz=120,
        visibility=dict(checks=2, awake_unlocked=2, draws=3600, visible=3600, maximum_hz=120),
        interval_ms=[1000 / 120] * 3600,
        before=snap(start, flip_start, max(0, flip_start - 1)),
        after=snap(start + 3600, flip_start + flips, max(0, flip_start + good - 1)),
    )


def hc(n):
    return "state 1 | " + " | ".join(
        f"{qos} smt prim {n} sec-free 2 sec-cont 3 E 4"
        for qos in ("ui", "background", "utility", "rt")
    )


def sample():
    d = dict(
        synthetic=True,
        drag=[dict(drag(start=3600 * i), run_id=str(i)) for i in range(3)],
        e1=2,
        dpt_enabled=1,
        t4_flips=3600,
        imports=5,
        present_n=3600,
        floor_mhz=2200,
        mark_p99_us=20,
        fence_p99_us=20,
        route=1,
        samples_each=100,
        ui_p=99,
        bg_p=5,
        ui_residency=0.99,
        spill_penalty=0.01,
        pipe_rtt_p99_us=100,
        ws_frames=3600,
        metal_cache_hits=12,
        age_ms=2,
        intel_hybrid_cores=dict(before=hc(1), after=hc(2)),
        raw={"flmhpm.smc": "vsmc=1 " + " ".join(
            f"{key}=0{'mW' if key.startswith('p_') else ''} {key}_state=valid {key}_age_ms=2"
            for key in SMC_DOMAINS
        )},
        cycles=300,
        passed=21,
        failed=[],
    )
    d.update(
        dict.fromkeys(
            "poll_fallback vbl_miss copy_failures plane_faults underruns ats_faults fault_fallback fence_timeout ws_late hot_compiles overloads late io_errors".split(),
            0,
        )
    )
    part = dict(status="observed", ms=1.0)
    d["system_cts"] = dict(
        compute=dict(
            collector="system_cts_probe.compute",
            source="mps_vision_probe",
            evidence_mode="observed_auto",
            device="fixture",
            status="observed",
            cts_v_required=[],
            matrix=dict(part, max_abs_error=0.0),
            blur=dict(part, peak=40.0, neighbor=20.0, sum=255.0),
            vision=dict(part, dimensions=768, distance=0.0, control_distance=1.0, rectangles=1),
        ),
        video=dict(
            collector="system_cts_probe.video",
            source="vt_roundtrip --metal-first",
            evidence_mode="observed_auto",
            status="observed",
            bootstrap="metal-first",
            metal_device="Intel Arc Graphics",
            metal_init_ms=40.0,
            frames=24,
            encode_fps=200.0,
            decode_fps=400.0,
            first_frame_ms=100.0,
            startup_to_first_frame_ms=150.0,
            hardware_encode=True,
            hardware_decode=True,
            direct=dict(status="observed", bootstrap="direct", metal_device=None,
                        metal_init_ms=0, frames=24, encode_fps=200.0, decode_fps=400.0,
                        first_frame_ms=100.0, startup_to_first_frame_ms=110.0,
                        hardware_encode=True, hardware_decode=True),
            cts_v_required=[],
        ),
        storage=dict(
            collector="system_cts_probe.storage",
            source="uncached tmpfile F_NOCACHE",
            evidence_mode="observed_auto",
            size_mib=16,
            samples=128,
            write_mib_s=1000.0,
            read_mib_s=1200.0,
            random_4k_p99_us=90.0,
            cts_v_required=[],
            nvme=dict(
                collector="system_cts_probe.nvme",
                source="ioreg IONVMeBlockStorageDevice + diskutil",
                evidence_mode="observed_auto",
                values=[dict(device_model="WD PC SN740", smart_status="Verified")],
                cts_v_required=[],
            ),
        ),
        network=dict(
            evidence_mode="observed_auto",
            cts_v_required=[],
            wifi=dict(
                collector="system_cts_probe.wifi",
                source="CoreWLAN",
                evidence_mode="observed_auto",
                connected=True,
                power_on=True,
                rate_mbps=1441,
                values=[dict(status="spairport_status_connected", phy="802.11ax", rate_mbps=1441)],
                cts_v_required=[],
            ),
            default_rssi=dict(
                collector="system_cts_probe.rssi",
                source="CoreWLAN",
                evidence_mode="observed_auto",
                dbm=-50,
            ),
            bluetooth=dict(
                collector="system_cts_probe.bluetooth",
                source="IOBluetooth",
                evidence_mode="observed_auto",
                values=["attrib_on"],
                cts_v_required=[],
            ),
        ),
        peripherals=dict(
            evidence_mode="observed_auto",
            cts_v_required=[],
            gestures=dict(
                collector="system_cts_probe.gestures",
                source="ioreg AppleMultitouchTrackpadHIDEventDriver",
                evidence_mode="observed_auto",
                values=["AppleMultitouchTrackpadHIDEventDriver"],
                mt_hid_device=True,
                report_rate_hz=120,
                four_finger_gestures=True,
                cts_v_required=[],
            ),
            keyboard=dict(
                collector="system_cts_probe.keyboard",
                source="ioreg IOService",
                evidence_mode="observed_auto",
                values=["ApplePS2Keyboard"],
                cts_v_required=[],
            ),
            camera=dict(
                collector="system_cts_probe.camera",
                source="ioreg IOUSBHostDevice UVC + SPCameraDataType",
                evidence_mode="observed_auto",
                values=["FHD Camera"],
                frames_captured=5,
                cts_v_required=[],
            ),
            usb_c=dict(
                collector="system_cts_probe.usb_c",
                source="ioreg AppleUSBHostPort",
                evidence_mode="observed_auto",
                values=["SS02@0d100000"],
                port_count=1,
                ports=[dict(name="SS02@0d100000", connector_type=9)],
                cts_v_required=[],
            ),
            thunderbolt=dict(
                collector="system_cts_probe.thunderbolt",
                source="system_profiler SPThunderboltDataType",
                evidence_mode="observed_auto",
                values=["Thunderbolt Bus 0"],
                cts_v_required=[],
            ),
        ),
        power_thermal=dict(
            collector="system_cts_probe.power",
            source="debug.flmhpm.smc",
            evidence_mode="observed_auto",
            domains={k: dict(status="valid", state="valid", age_ms=2, value=1) for k in SMC_DOMAINS},
            battery=dict(
                collector="system_cts_probe.battery",
                source="pmset -g batt",
                evidence_mode="observed_auto",
                state="100%; charged",
            ),
            wake=dict(
                collector="system_cts_probe.wake",
                source="pmset stats + ioreg IOPMrootDomain/S0ixStandby",
                evidence_mode="observed_auto",
                sleep_count=2,
                dark_wake_count=0,
                user_wake_count=2,
                sleep_disabled=False,
                s0ix_driver=True,
                s0ix_sleep_count=2,
                last_sleep="#2 D0 verified, CTL1/2 vs post-write: SleepAction same, WakeAction same, restore: D0 restored",
                lpit_status="ok",
                cts_v_required=[],
            ),
            cts_v_required=[],
        ),
    )
    # Synthetic only. Keep the expected contracts independent of production code.
    apple = dict(model="fixture", build="test", protocol="fixture-v1",
                 source="apple-physical", source_verified=True)
    for side in ("local", "native"):
        apple[side] = dict(protocol="fixture-v1", workload_version="test-v1",
                           resolution=[2880, 1920], hz=120, power="ac",
                           runs=[dict(run_id=f"{side}-{i}") for i in range(3)])
    for key, metric, unit, direction, value in [
        ("graphics", "drag_stutters", "count", "lower", 0),
        ("compute_media", "encode_throughput", "fps", "higher", 60),
        ("cpu", "pipe_rtt_p99", "us", "lower", 100),
        ("input_audio", "audio_overloads", "count", "lower", 0),
        ("network_storage", "sequential_read", "GB/s", "higher", 3),
        ("power", "idle_power", "W", "lower", 5),
    ]:
        apple[key] = dict(metric=metric, unit=unit, direction=direction,
                          local=value, native=value)
        for side in ("local", "native"):
            for run, delta in zip(apple[side]["runs"], (1, -1, 0)):
                run[key] = max(0, value + delta) if value else 0
    d["apple"] = apple
    return d


class Test(unittest.TestCase):
    def test_madt(self):
        ids = IDS + [64, 66]
        result = madt(oem(ids))
        self.assertEqual(result, madt(oem(ids[::-1])))
        self.assertEqual(sum(result) % 256, 0)
        self.assertEqual(list(result[47 : 47 + 8 * 16 : 8]), IDS)
        self.assertEqual(
            result[44 + 128 : 44 + 384],
            bytes([0, 8, 16, 255, 0, 0, 0, 0])
            + b"".join(struct.pack("<BBBBI", 0, 8, i, 255, 0) for i in range(17, 48)),
        )

    def test_reject(self):
        ids = IDS + [64, 66]
        invalid = oem(ids)
        invalid[9] ^= 1
        for d in [
            invalid,
            b"",
            oem(ids[:-1]),
            oem(ids + [32]),
            oem(ids, b"\x09\x00"),
            oem(ids, b"\xff"),
            oem(ids, b"\0\2"),
            oem(ids)[:-1],
        ]:
            with self.assertRaises(ValueError):
                madt(d)

    def test_madt_lengths(self):
        ids = IDS + [64, 66]
        for kind, length in {0: 8, 1: 12, 2: 10, 3: 8, 4: 6, 5: 12, 9: 16, 10: 12, 255: 8}.items():
            for size in (2, length - 1, length + 1):
                with self.subTest(kind=kind, size=size), self.assertRaises(ValueError):
                    madt(oem(ids, bytes([kind, size]) + bytes(size - 2)))
            if kind in (1, 2, 3, 5):
                record = bytes([kind, length]) + bytes(length - 2)
                self.assertIn(record, madt(oem(ids, record)))

    def test_madt_envelope(self):
        for offset, value in [
            (16, b"BAD"),
            (40, b"\x02"),
            (56, bytes(4)),
            (50, b"\1"),
            (52, b"\3"),
            (332, b"\x01"),
            (334, b"\x05\x00"),
            (336, bytes(4)),
            (340, b"\x00"),
            (341, b"\x01"),
            (848, b"\x01\x0c"),
        ]:
            data = oem(IDS + [64, 66])
            data[offset:offset + len(value)] = value
            data[9] = (data[9] - sum(data)) % 256
            with self.subTest(offset=offset), self.assertRaises(ValueError):
                madt(data)
        for tail in [
            struct.pack("<BBHIB3s", 10, 12, 0x000D, 0xFFFFFFFF, 1, bytes(3)),
            bytes([4, 6]) + bytes(4),
            bytes([0, 8]) + bytes(6),
            (bytes([5, 12]) + bytes(10)) * 2,
            bytes([5, 12, 1, 0]) + bytes(8),
        ]:
            with self.assertRaises(ValueError):
                madt(oem(IDS + [64, 66], tail))
        for size in (848, 864):
            data = oem(IDS + [64, 66])[:848] + (bytes([3, 8]) + bytes(6)) * ((size-848)//8)
            struct.pack_into("<I", data, 4, size)
            data[9] = (data[9] - sum(data)) % 256
            with self.assertRaises(ValueError):
                madt(data)

    def test_dsdt(self):
        ec, bat = dsdt.EC, dsdt.BAT
        nodes = {p: ("Device", 1, "") for p in
                 (ec, bat, "_SB_.AC0_", "_SB_.PC00.LPCB.PS2K")}
        for name in (ec + ".ECAV", bat + ".DVOT"):
            nodes[name] = ("Integer", 1, "")
        nodes[ec + ".ECW1"] = ("Region", 1, "[EmbeddedControl] Addr 0000 Len 0100")
        for name, (off, size) in dsdt.FIELDS.items():
            nodes[ec + "." + name] = ("RegionField", 1, f"Rgn [ECW1] Off {off:X} Len {size:X} Acc 01")
        self.assertEqual(len(dsdt.RENAMES), 6)
        for path in dsdt.RENAMES:
            nodes[path] = ("Method", 1, "Args 0 Len 0010")
        dsdt.verify(nodes)
        for path, target in dsdt.RENAMES.items():
            dest = path.rsplit(".", 1)[0] + "." + target
            for bad in ({dest: nodes[path]}, {path: ("Method", 1, "Args 1 Len 0010")},
                        {path: ("Method", 2, "Args 0 Len 0010")}):
                with self.assertRaises(ValueError):
                    dsdt.verify({**nodes, **bad})
            with self.assertRaises(ValueError):
                dsdt.verify({k: v for k, v in nodes.items() if k != path})
        with self.assertRaises(ValueError):
            dsdt.verify({**nodes, ec + ".B0VL": nodes[ec + ".B0RC"]})
        with self.assertRaises(ValueError):
            dsdt.verify({**nodes, ec + ".ECRB": nodes[ec + ".ECW1"]})
        with self.assertRaises(ValueError):
            dsdt.verify({**nodes, "_SB_.PC00.LPCB.ECW1": ("Region", 1, "[SystemMemory] Addr 0000 Len 0100")})
        row = " 0  _SB_ Device 0x1000 000 \n 1  AC0_ Device 0x2000 001 \n"
        end = "Namespace node count: 2"
        self.assertIn("_SB_.AC0_", dsdt.namespace(row + end))
        with self.assertRaises(ValueError):
            dsdt.namespace(row * 2 + end)
        with self.assertRaises(ValueError):
            dsdt.namespace(row + "Namespace node count: 3")

    def test_ec_profile(self):
        daily = compose("daily-native")
        patch, = [p for p in daily["Kernel"]["Patch"]
                  if p["Identifier"] == "com.apple.driver.AppleACPIEC"]
        self.assertTrue(patch["Enabled"])
        patch["Enabled"] = False
        self.assertEqual(daily, compose("lab-no-ec-patch"))

    def test_drift(self):
        self.assertIsNone(drift.loaded("unavailable"))
        self.assertEqual(drift.loaded(" 56 as.vit9696.Lilu (1.7.2) UUID"),
                         {"as.vit9696.Lilu": "1.7.2"})
        self.assertEqual(drift.relaxed("secret=123 amfi=0x80 amfi_get_out_of_my_way=1"),
                         "amfi=0x80 amfi_get_out_of_my_way=1")
        self.assertEqual(drift.relaxed("amfi=0"), "none detected")
        self.assertEqual(drift.relaxed(None), "unknown")
        self.assertEqual(drift.compare("missing", "abc"), "unverified")
        self.assertEqual(drift.compare("abc", "abc"), "match")
        self.assertEqual(drift.compare("def", "abc"), "drift")

    def test_display(self):
        display = board / "display"
        raw = (display / "DisplayProductID-142.plist").read_bytes()
        self.assertEqual(raw, subprocess.check_output(
            [sys.executable, "-B", display / "generate.py"]))
        self.assertEqual(hashlib.sha256(raw).hexdigest(),
                         "69929ed19a09c83e70571a55cffe258008f55a44d6c99a788bd2143cb6a04970")
        profile = plistlib.loads(raw)
        self.assertEqual((profile["DisplayVendorID"], profile["DisplayProductID"]),
                         (0x148F, 0x142))
        modes = profile["scale-resolutions"]
        self.assertEqual(len(set(modes)), 20)
        for variant, tail in enumerate(((), (1, 0x200000), (1,), (9, 0xA00000))):
            group = modes[5 * variant:5 * (variant + 1)]
            self.assertEqual([struct.unpack_from(">II", m) for m in group],
                             [(2560, 1706), (2880, 1920), (3072, 2048),
                              (3360, 2240), (3456, 2304)])
            for mode in group:
                self.assertEqual(mode[8:], struct.pack(">" + "I" * len(tail), *tail))
        self.assertEqual(len(modes), 20)

    def test_profiles(self):
        for name in (
            "daily-native",
            "lab-no-ec-patch",
            "lab-ui-pcore",
            "lab-e1-zerocopy",
            "lab-s0ix",
            "lab-nmtrust",
        ):
            c = compose(name)
            g = c["PlatformInfo"]["Generic"]
            for key in ("MLB", "SystemUUID", "SystemSerialNumber"):
                self.assertEqual(set(g[key].replace("-", "")), {"0"})
            self.assertEqual(g["ROM"], bytes(6))
            for tag in [b"XeGfx", b"PNLF", b"FLMHHybridPM", b"FTSC-OFF"]:
                self.assertNotIn(tag, plistlib.dumps(c))
            args = c["NVRAM"]["Add"][GUID]["boot-args"].split()
            self.assertEqual([arg for arg in args if arg.startswith("hcboost=")], ["hcboost=0"])
            self.assertEqual("-hctput" in args, name != "lab-ui-pcore")
            self.assertEqual("intelxe_surfvram=2" in args, name == "lab-e1-zerocopy")
            self.assertEqual(len(c["ACPI"]["Add"]), 12 if name == "lab-s0ix" else 8)
            self.assertEqual(
                any(i["BundlePath"] == "NMTrust.kext" for i in c["Kernel"]["Add"]),
                name == "lab-nmtrust",
            )

    def test_dual(self):
        self.assertTrue(report(drag(3597))["engineering"])
        self.assertFalse(report(drag(3597))["ultimate"])
        self.assertFalse(report(drag(3596))["engineering"])
        self.assertFalse(report(drag(1800, 1800))["engineering"])
        self.assertFalse(report(drag(0, 0))["ultimate"])
        doc = drag()
        doc["before"] = {}
        self.assertFalse(report(doc)["ultimate"])

    def test_contradiction(self):
        for key, value in [
            ("intelxe.surfvram_stats", "surfvram 0"),
            ("nmxaccel_vbl_miss", 6),
            ("intelxefb_frame_trace_summary", "pipe=0 epoch=7"),
        ]:
            d = sample()
            d["drag"][1]["after"][key] = value
            self.assertFalse(evaluate(d)["contract_passed"])

    def test_first_epoch(self):
        for start in (0, 1, 3600):
            r = report(drag(start=start))
            self.assertEqual((r["R_scan"], r["R_flip"]), (1, 1))
            self.assertTrue(r["ultimate"])
            self.assertEqual((r["a_scan_n"], r["b_scan_n"]), (start, start + 3600))
        self.assertFalse(report(drag(1, 1))["ultimate"])

    def test_histogram(self):
        key = "intelxefb_frame_trace_summary"
        for side in ("before", "after"):
            for field in ("flip_dhw2", "flip_dhw_gt2"):
                for replacement in ("", f"{field}=70"):
                    d = sample()
                    snap = d["drag"][1][side]
                    snap[key] = snap[key].replace(f"{field}=0", replacement)
                    self.assertFalse(report(d["drag"][1])["engineering"])
                    self.assertFalse(evaluate(d)["contract_passed"])

    def test_windows(self):
        d = sample()
        for second in (drag(start=0), drag(start=3599), drag(start=3600, flip_start=3599)):
            d["drag"][1] = dict(second, run_id="1")
            self.assertFalse(evaluate(d)["contract_passed"])
        for epochs, ok in [((7, 7, 7), False), ((7, 8, 9), True), ((7, 9, 8), False)]:
            d["drag"] = [dict(drag(start=0, epoch=x), run_id=str(i)) for i, x in enumerate(epochs)]
            self.assertEqual(evaluate(d)["contract_passed"], ok)

    def test_raw(self):
        key = "intelxefb_tile4_stats"
        for field in ("dpt_enabled", "fault_fallback", "plane_faults", "underruns", "ats_faults"):
            for side in ("before", "after", "raw"):
                d = sample()
                d["raw"].update(d["drag"][-1]["after"])
                snap = d["raw"] if side == "raw" else d["drag"][0][side]
                old = int(field == "dpt_enabled")
                snap[key] = snap[key].replace(f"{field}={old}", f"{field}={1-old}")
                self.assertFalse(evaluate(d)["contract_passed"])
        d = sample()
        self.assertTrue(evaluate(dict(d, raw={**d["raw"], **d["drag"][-1]["after"]}))["contract_passed"])
        for raw in ({"intelxe.surfvram_stats": "surfvram 0"}, {"nmxaccel_vbl_miss": "6"},
                    {"vbl_miss": 1}, {"plane_faults": 1}, {"e1": 0}):
            self.assertFalse(evaluate(dict(d, raw={**d["raw"], **raw}))["contract_passed"])
        for field in ("plane_faults", "vbl_miss", "e1", "dpt_enabled"):
            d["drag"][0]["before"][field] = 99
            self.assertFalse(evaluate(d)["contract_passed"])
            del d["drag"][0]["before"][field]
        del d["drag"][0]["before"][key]
        self.assertFalse(evaluate(d)["contract_passed"])

    def test_smc_domains(self):
        d = sample()
        d["smc_valid"] = True
        text = d["raw"]["flmhpm.smc"]
        for state in ("valid", "stale", "hw_read_failed", "unpolled"):
            d["raw"]["flmhpm.smc"] = text + f" battery_dk=3089 battery_dk_state={state} battery_dk_age_ms=10001"
            result = evaluate(d)
            self.assertTrue(result["smc_valid"])
            self.assertEqual(tuple(result["smc_domains"]), SMC_DOMAINS)
        for key in SMC_DOMAINS:
            for bad in ("stale", "hw_read_failed", "rapl_baseline_pending", "unpolled", "?"):
                d["raw"]["flmhpm.smc"] = text.replace(key + "_state=valid", key + "_state=" + bad)
                self.assertFalse(evaluate(d)["layers"]["io"])
            for age in ("", "-1", "2001", "18446744073709551615"):
                d["raw"]["flmhpm.smc"] = text.replace(key + "_age_ms=2", key + "_age_ms=" + age)
                self.assertFalse(evaluate(d)["smc_valid"])
        for bad_vsmc in ("vsmc=0", "vsmc=0 vsmc=0", "vsmc=?", "vsmc=1 vsmc=1", ""):
            d["raw"]["flmhpm.smc"] = text.replace("vsmc=1", bad_vsmc)
            res = evaluate(d)
            self.assertFalse(res["smc_valid"])
            self.assertFalse(res["contract_passed"])
        d["raw"]["flmhpm.smc"] = ("vsmc=1 gt_valid=0 gt_temp=-1 pkg_temp=-1 "
                                  "p_pkg=0mW p_ia=0mW p_gt=0mW fans=3600/3240 rpm")
        result = evaluate(d)
        self.assertFalse(result["layers"]["io"])
        self.assertEqual(result["smc_domains"]["fan1"]["value"], 3240)
        self.assertEqual(result["smc_domains"]["p_pkg"]["status"], "unverified")
        d["raw"] = {}
        self.assertFalse(evaluate(d)["smc_valid"])

    def test_hybrid_delta(self):
        old = ("state 1 strict-ok | bg E/P 2/8 | fg P/E 30/4 | utility E/P 2/1 "
               "| smt prim 20 sec-free 8 sec-cont 2")
        new = old.replace("2/8", "5/9").replace("prim 20", "prim 25")
        r = placement_delta(old, new)
        self.assertEqual(r["status"], "unverified")
        self.assertEqual(r["delta"]["background"]["e"], 3)
        self.assertEqual(r["delta"]["aggregate"]["p_primary"], 5)
        self.assertIsNone(r["delta"]["rt"]["idle_smt"])
        for after in (
            None,
            42,
            hc(1),
            hc(0),
            hc(2).replace("rt smt", "missing"),
            hc(0) + " | rt smt prim 2 sec-free 2 sec-cont 2 E 2",
        ):
            d = sample()
            d["intel_hybrid_cores"].update(after=after, status="observed")
            self.assertFalse(evaluate(d)["layers"]["scheduler"])
            self.assertFalse(evaluate(d)["contract_passed"])
        self.assertEqual(placement_delta(hc(1), hc(3))["delta"]["rt"]["p_primary"], 2)

    def test_scheduler(self):
        d = sample()
        for bad in (dict(ui_p=0, bg_p=100), dict(ui_p=True), dict(bg_p=-1),
                    dict(samples_each=100.0), dict(ui_p=101), dict(bg_p=0)):
            self.assertFalse(evaluate(dict(d, **bad))["contract_passed"])

    def test_metadata(self):
        for key in ("model", "build", "protocol", "metric", "unit"):
            d = sample()
            row = d["apple"]["graphics"] if key in ("metric", "unit") else d["apple"]
            for value in (True, float("nan"), 123, "", "   "):
                row[key] = value
                self.assertFalse(evaluate(d)["contract_passed"])

    def test_extremes(self):
        d = sample()
        self.assertFalse(evaluate(dict(d, cycles=10**400))["contract_passed"])
        d["apple"]["graphics"]["native"] = 10**400
        self.assertFalse(evaluate(d)["contract_passed"])
        doc = dict(drag(), interval_ms=[5e-324])
        with self.assertRaisesRegex(ValueError, "duration too small"):
            report(doc)
        for script, args, data in [
            ("frame-pacing/report.py", [], doc),
            ("perf-suite/ui_smoothness_6layer.py", ["--mode", "signoff", "--evidence"],
             dict(sample(), drag=[doc], cycles=10**400)),
        ]:
            result = subprocess.run([sys.executable, "-B", root / "tools" / script, *args, "/dev/stdin"],
                                    input=json.dumps(data), text=True, capture_output=True)
            self.assertEqual(result.returncode, 1, result.stderr)
            self.assertFalse(json.loads(result.stdout, parse_constant=self.fail)["signoff"])

    @unittest.skipUnless(sys.platform == "darwin", "requires CoreAudio headers")
    def test_audio_cleanup_and_rank(self):
        # Interpose every device operation. Never start the host audio device.
        source = r"""
#import "common.h"
#import <CoreAudio/CoreAudio.h>
#include <unistd.h>
#include <assert.h>
static char failure, calls[16];
static int step(char c) {
    calls[strlen(calls)] = c;
    return c == failure;
}
static Float64 rate = 48000;
static UInt32 frames = 128;
static void *prop(UInt32 sel) {
    return sel == kAudioDevicePropertyNominalSampleRate ? (void *)&rate : (void *)&frames;
}
#define AudioObjectSetPropertyData(d,a,q,z,s,v) (step('X') ? 1 : (memcpy(prop((a)->mSelector),v,s),0))
#define AudioObjectGetPropertyData(d,a,q,z,s,v) (memcpy(v,prop((a)->mSelector),*(s)),0)
#define usleep(...) (void)0
#define AudioObjectAddPropertyListener(...) step('A')
#define AudioDeviceCreateIOProcID(...) step('C')
#define AudioDeviceStart(...) step('S')
#define sleep(...) step('W')
#define AudioDeviceStop(...) step('T')
#define AudioDeviceDestroyIOProcID(...) step('D')
#define AudioObjectRemovePropertyListener(...) step('R')
#define main probe
#include "coreaudio_rt_probe.m"
#undef main
int main(void) {
    assert(p99Index(2) == 1 && p99Index(100) == 98 && p99Index(101) == 99);
    for (const char *p = "ACSWTDR"; *p; ++p) {
        memset(calls, 0, sizeof(calls));
        failure = *p;
        assert(capture(1) == 2);
        const char *expected = *p == 'A' ? "A" : *p == 'C' ? "ACR" :
                               *p == 'S' ? "ACSDR" : "ACSWTDR";
        assert(strcmp(calls, expected) == 0);
    }
    memset(calls, 0, sizeof(calls));
    failure = 'S';
    assert(measure(1, rate, frames, 44100, 64) == 2);
    assert(rate == 48000 && frames == 128);
    assert(strcmp(calls, "XXACSDRXX") == 0);
}
"""
        with tempfile.TemporaryDirectory(prefix="matebook14-native-fix-") as tmp:
            binary = Path(tmp) / "audio"
            subprocess.run(
                ["clang", "-fobjc-arc", "-fblocks", "-I", root / "tools/perf-suite",
                 "-x", "objective-c", "-", "-framework", "Foundation", "-o", binary],
                input=source, text=True, check=True,
            )
            subprocess.run([binary], check=True)

    def test_gate(self):
        d = sample()
        self.assertTrue(evaluate(d)["contract_passed"])
        for key, value in dict(
            route=2,
            e1=0,
            apple={},
            drag=[drag(1800, 1800)] * 3,
            age_ms=None,
            cycles=0,
            present_n=0,
            samples_each=0,
            passed=20,
            mark_p99_us=float("nan"),
            ui_residency=True,
            plane_faults=1,
            dpt_enabled=0,
        ).items():
            with self.subTest(key=key):
                self.assertFalse(evaluate(dict(d, **{key: value}))["contract_passed"])
        self.assertFalse(evaluate(dict(d, drag=[drag()] * 3))["contract_passed"])
        # The source marker controls eligibility, not the numerical thresholds.
        self.assertFalse(evaluate(d)["signoff"])
        for k in d.keys() - {"synthetic"}:
            with self.subTest(missing=k):
                self.assertFalse(
                    evaluate({i: x for i, x in d.items() if i != k})["contract_passed"]
                )
