"""Offline checks for the cold-process runner. No Metal device required."""
import argparse
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

TOOLS = Path(__file__).resolve().parents[1] / "tools"
sys.path.insert(0, str(TOOLS / "perf-suite"))
import bench_metal_first_frame as bench
import bench_compositor_ab as pacing
import profile_spvpack as profile


def sample(plugin, arm="A", digest="a", work="system"):
    return dict(workload=work, arm=arm, driver=str(plugin / "Contents/MacOS/NVMTLDriver"),
                first_frame_ms=20.25, spvpack_mapped=arm != "A", pixel_sha256=digest*64,
                spvpack_hit=False, specialized_hit=False, cache_hit=False,
                libLLVM_mapped=arm == "A", libnvmtl_translate_mapped=True)


class ColdFirstFrameTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name).resolve()
        self.plugin = self.root / "NVMTLDriver.bundle"
        exe = self.plugin / "Contents/MacOS/NVMTLDriver"
        exe.parent.mkdir(parents=True)
        exe.write_bytes(b"fake driver")
        self.seed = self.root / "seed.spvpack"
        self.seed.write_bytes(b"fake seed")

    def test_cold_launch_isolates_all_cache_layers(self):
        inherited = dict(NVMTL_NO_SEED_CACHE="1", NVMTL_SEED_SPVCACHE="/shared", NVMTL_SEED_AIRCACHE="/shared",
                         NVMTL_SPVCACHE_OFF="1", NVMTL_SEED_PACK="/old", MESA_SHADER_CACHE_DIR="/old",
                         DYLD_INSERT_LIBRARIES="/unrelated", PATH="/bin")
        env = bench.cold_env(self.root, None, inherited)
        for name in ("NVMTL_NO_SEED_CACHE", "NVMTL_SEED_SPVCACHE", "NVMTL_SEED_AIRCACHE",
                     "NVMTL_SPVCACHE_OFF", "NVMTL_SEED_PACK", "DYLD_INSERT_LIBRARIES"):
            self.assertNotIn(name, env)
        self.assertEqual(env["NVMTL_PROCESS_ENV"], "1")
        self.assertEqual(env["NVMTL_SEED_SPVPACK"], "0")
        self.assertEqual(env["NVMTL_SEED_CACHE"], "0")
        roots = {Path(env[k]) for k in ("NVMTL_AIRCACHE", "NVMTL_SPVCACHE", "NVMTL_VKPCACHE", "MESA_SHADER_CACHE_DIR")}
        self.assertEqual(len(roots), 4)
        self.assertTrue(all(p.parent == self.root and not list(p.iterdir()) for p in roots))

    def test_replay_uses_fresh_process_inputs_and_rotates_arms(self):
        calls = []

        def fake_child(command, env, timeout):
            self.assertEqual(command[:4], [bench.ROOT / "hacktion", "run", "--plugin", self.plugin])
            self.assertNotIn("sudo", command)
            root = Path(env["TMPDIR"])
            self.assertNotIn(root, [c[0] for c in calls])
            files = {p.name for p in root.rglob("*") if p.is_file()}
            current = env["NVMTL_SEED_SPVPACK"]
            self.assertIn(current, ("0", str(self.seed)))
            calls.append((root, current, files))
            for name in ("air/new.ll", "air/index.plist", "spv/new.c3.spv", "vk/state.nvpc", "mesa/state"):
                (root / name).write_text("cached")
            return sample(self.plugin, "A" if current == "0" else "B"), ""

        args = argparse.Namespace(plugin=self.plugin, workloads=["system"], repeats=2, prewarm="B",
                                        logs=False, timeout=10)
        with patch.object(bench.subprocess, "run") as compile_cmd, patch.object(bench, "run_child", fake_child):
            report = bench.benchmark(args, {"A": None, "B": self.seed}, self.root)
        self.assertEqual(compile_cmd.call_count, 1)
        self.assertEqual(len(calls), 9)
        self.assertEqual([row["arm"] for row in report["trials"]],
                         ["A", "B", "B+spv", "B+spv+air", "B", "B+spv", "B+spv+air", "A"])
        self.assertEqual([c[2] for c in calls[:5]],
                         [set(), set(), set(), {"new.c3.spv"}, {"new.c3.spv", "new.ll"}])
        self.assertTrue(all(not root.exists() for root, _, _ in calls))
        self.assertEqual(report["summary"]["B"]["system"]["spvpack_hit"], 0)
        self.assertEqual(report["summary"]["A"]["system"]["libLLVM_mapped"], 2)

    def test_wrong_image_unmapped_pack_and_missing_fields_fail_closed(self):
        for key in ("driver", "spvpack_mapped", "libLLVM_mapped", "pixel_sha256", "first_frame_ms"):
            with self.subTest(key=key):
                row = sample(self.plugin, "B")
                for invalid in (None, ""):
                    row[key] = invalid
                    row.pop("error", None)
                    bench.validate(row, "system", self.plugin, self.seed)
                    self.assertIn("error", row)
                del row[key]
                row.pop("error", None)
                bench.validate(row, "system", self.plugin, self.seed)
                self.assertIn("error", row)
        row = sample(self.plugin, "B")
        bench.validate(row, "system", self.plugin, None)
        self.assertIn("error", row)

    def test_hash_drift_and_failure_are_not_zero_llvm_successes(self):
        rows = [sample(self.plugin), sample(self.plugin, "B", "b"),
                dict(arm="A", workload="metal", error="timeout"), sample(self.plugin, "B", work="metal")]
        stats = bench.summarize(rows)
        self.assertIsNone(stats["A"]["system"]["median_ms"])
        self.assertIsNone(stats["B"]["system"]["libLLVM_mapped"])
        self.assertEqual(stats["A"]["metal"]["passed"], 0)
        self.assertEqual(stats["B"]["metal"]["passed"], 1)
        self.assertEqual(stats["B"]["metal"]["libLLVM_mapped"], 0)
        self.assertTrue(all("hash drift" in r["error"] for r in rows[:2]))

    def test_bad_options_and_invalid_child_json(self):
        for specs in [["A=0", "A=0"], ["../A=0"], ["B="], ["B"]]:
            with self.assertRaises(ValueError):
                bench.parse_packs(specs)
        row, _ = bench.run_child([sys.executable, "-c", "print('bogus')"], os.environ, 5)
        self.assertIn("error", row)
        row, _ = bench.run_child([sys.executable, "-c", "print('{}'); exit(1)"], os.environ, 5)
        self.assertIn("error", row)


class ProfilePackTests(unittest.TestCase):
    def test_observed_entry_selection_preserves_indices_and_identity(self):
        names = profile.observed_names([
            'pid 1 NVMTL: newFunctionWithDescriptor: "F7V" specializedName "alt"',
            'pid 2 NVMTL: newComputePipelineStateWithFunction: rgb -> 0x12',
            'pid 3 NVMTL: variant cache: hit F7V (bitcode)',
            'unrelated F7H',
        ])
        self.assertEqual(names, {"F7V", "rgb"})
        pack = profile.pack
        libs = {pack.sha(b"lib"): dict(v=1, length=80, blobs=[[0, "F7V", "kernel"], [40, "F7H", "kernel"]],
                                      externs=["helper"])}
        entries = {(pack.sha(name), 3): (True, pack.GRID | pack.COMPLETE | pack.REFL, 256, 0,
                                           pack.SPV + bytes(16), pack.encode(dict(entry_point=name.decode())), b"")
                   for name in [b"F7V", b"F7H", b"F7V_extra"]}
        source = pack.archive(libs, entries, "tag", pack.sha(b"pipeline"))
        image, info = profile.compact(source, names)
        self.assertEqual(info["entry_count"], 1)
        self.assertEqual(info["unmatched"], ["rgb"])
        self.assertEqual(info["nvpc_manifest_sha256"], pack.sha(b"pipeline").hex())
        self.assertEqual(info["translator_tag"], "tag")
        _, _, off, length, _ = pack.LIB.unpack_from(image, pack.HEADER.size)
        self.assertEqual(json.loads(image[off:off+length]), libs[pack.sha(b"lib")])
        self.assertEqual(pack.ENTRY.unpack_from(image, pack.HEADER.size+pack.LIB.size)[0], pack.sha(b"F7V"))
        with self.assertRaises(ValueError):
            profile.compact(source, {"not-in-pack"})
        with self.assertRaises(ValueError):
            profile.compact(source[:-1], names)


class PresentationTests(unittest.TestCase):
    def test_discarded_drawables_still_have_gpu_timings(self):
        rows = []
        for i in range(3):
            t = 1 + i * .008
            rows.append(dict(round=0, index=i, origin=1, target=t, wake=t, acquire=t,
                             acquired=t, commit=t, committed=t+.0001, completed=True,
                             gpu_start=t+.001, gpu_end=t+.002, presented_callback=t+.003))
        data = dict(clock="CACurrentMediaTime", submitted=3, timeline=rows, main_entry=.5,
                    first_presented=0, frames=[[0, i, 1, 0] for i in range(3)])
        result = pacing.client_stats("scroll", data)
        self.assertEqual(result["presentation"], "unverified")
        self.assertIsNone(result["startup_ms"])
        self.assertEqual(result["shown"], 0)
        self.assertEqual(result["discarded"], 3)
        self.assertEqual(result["interval_ms"], {"n": 0})
        self.assertIsNone(result["over_12_5_ms"])
        self.assertAlmostEqual(result["gpu_end_interval_ms"]["p99"], 8)
        self.assertAlmostEqual(result["commit_to_gpu_end_ms"]["p50"], 2)

    def test_surface_identification_stays_local_and_rejects_ambiguous_ids(self):
        rows = [dict(iosurface_id=i, completed=True, gpu_start=1, gpu_end=1.002) for i in (1, 2, 3, 4)]
        shared = "item 7: surface 1 1800x1200 pitch 7424 -> the family's VRAM"
        private = "item 7: surface 2 1800x1200 plane 0 -> a private image, copied in and out"
        text = "\n".join([shared, private, "UMA surface 2 flags 101 failed VkResult -1 errno 28",
                          shared.replace("surface 1", "surface 3"), private.replace("surface 2", "surface 3")])
        stats = pacing.surface_stats(rows, text)
        self.assertEqual(stats["shared"]["frames"], 1)
        self.assertEqual(stats["private_copy"]["enospc_frames"], 1)
        self.assertEqual(stats["unknown"]["frames"], 2)
        self.assertAlmostEqual(stats["private_copy"]["gpu_ms"]["p50"], 2)

    def test_due_and_miss_on_opposite_sides_of_sample_boundary(self):
        def point(t, due, miss):
            return dict(monotonic=t, cpu_seconds={}, screen_locked=True, build_processes=0,
                        sysctls={"kern.bootsessionuuid":"same", "debug.nmxaccel_vbl_due":str(due),
                                 "debug.nmxaccel_vbl_nophase":"0", "debug.nmxaccel_vbl_unknown":"0",
                                 "debug.nmxaccel_vbl_miss":str(miss)})
        data = pacing.system_stats([point(1, 10, 8), point(2, 12, 11)])
        self.assertIn("vbl_miss_pct", data["counter_window_skew"])
        self.assertEqual(data["counters"]["display_120hz"]["vbl_miss"], 3)
        self.assertIsNone(data["counters"]["display_120hz"]["vbl_miss_pct"])
        self.assertIn("unverified", data["deadlines"])
        legacy = [point(1, 10, 8), point(2, 12, 11)]
        for side in legacy:
            del side["sysctls"]["debug.nmxaccel_vbl_nophase"]
        partial = pacing.system_stats(legacy)
        self.assertIsNone(partial["counters"]["display_120hz"]["vbl_miss_pct"])
        self.assertNotIn("vbl_miss_pct", partial["counter_window_skew"])

    def test_deadline_ring_only_counts_new_consistent_pairs(self):
        a = {pacing.PRESENT: "surface token enter_ns deadline_ns ready_ns arm_ns live_ns hw_frame phase_known phase_miss cause\n"
                            "2 9 1000 2000 3000 4000 5000 4 1 1 2",
             pacing.PRODUCER: "surface token enter_ns deadline_ns marked_ns settled_ns worker_ready_ns arm_ns live_ns cause\n"
                             "2 9 1000 2000 900 2500 3000 4000 5000 2"}
        b = {pacing.PRESENT: a[pacing.PRESENT] + "\n2 10 6000 7000 8000 9000 10000 5 1 1 2",
             pacing.PRODUCER: a[pacing.PRODUCER] + "\n2 10 6000 7000 5900 7500 8000 9000 10000 2"}
        result = pacing.ring_stats([dict(sysctls=sc) for sc in (a, b, b)])
        self.assertEqual(result["joined"], 1)
        self.assertEqual(result["categories"], {"producer_miss": 1})
        self.assertEqual(result["all_us"]["enter_to_ready"]["p50"], 2)
        self.assertEqual(result["all_us"]["settled_to_worker_ready"]["p50"], .5)
        self.assertEqual(result["overwritten_windows"], 0)
        b[pacing.PRODUCER] = a[pacing.PRODUCER]
        result = pacing.ring_stats([dict(sysctls=sc) for sc in (a, b)])
        self.assertEqual(result["joined"], 0)
        self.assertEqual(result["rejected"]["missing_or_ambiguous_token"], 1)


if __name__ == "__main__":
    unittest.main()
