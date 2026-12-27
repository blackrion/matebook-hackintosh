import json
from pathlib import Path
import tempfile
import unittest

from test_frame_timeline import recording, trace


class Joins(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        (self.root/"frames.json").write_text(json.dumps(recording()))
        self.nmx = [1, 123, 77, 8, 9, 10, 100, 120, 80, 90, 0, 2]
        self.fb = [1, 123, 3, 7, 1, 0, 1, 2048]

    def put(self, index, *rows, epoch=42):
        name = list(trace.V2_ROWS)[index]
        fmt = trace.V2_ROWS[name]
        path = self.root/(name+".bin")
        head = trace.V2_HEADER.pack(0x32564558, 2, 64, fmt.size, len(rows), 0, 1, 1,
                                    1, len(rows), 0, epoch)
        path.write_bytes(head + b"".join(fmt.pack(*r) for r in rows))
        return path

    def context(self):
        ctx = trace.analyze(self.root)["context"]
        self.assertFalse(ctx["frame_join"])
        return ctx

    def test_absent(self):
        self.assertNotIn("nmx_fb_join", self.context())

    def test_actual_frame(self):
        self.put(0, self.nmx)
        for frame in [0, 101, 102]:
            self.fb[5] = frame
            self.put(1, self.fb)
            ctx = self.context()
            self.assertEqual(ctx["nmx_fb_join"]["matches"][0]["hw_frame"], frame)
            self.assertEqual(ctx["composition_join"]["status"], "UNVERIFIED")
            self.assertEqual(ctx["surface_fence_join"]["status"], "UNVERIFIED")

    def test_ambiguous_cookie_or_token(self):
        self.put(1, self.fb)
        for cookie, token in [(123, 78), (124, 77)]:
            self.put(0, self.nmx, [2, cookie, token, *self.nmx[3:]])
            self.assertFalse(self.context()["nmx_fb_join"]["matches"])
        self.put(0, self.nmx)
        self.put(1, self.fb, [2, 123, 4, 8, 2, 0, 1, 2048])
        self.assertFalse(self.context()["nmx_fb_join"]["matches"])

    def test_rejections(self):
        self.put(0, self.nmx)
        for flag in (32, 64, 128, 256, 512):
            self.put(1, [*self.fb[:-1], 2048 | flag])
            self.assertEqual(self.context()["join_rejections"]["invalid_present"], 1)
        self.put(1, self.fb)
        for status, kind in [(1, 2), (0, 3)]:
            self.put(0, [*self.nmx[:-2], status, kind])
            self.assertEqual(self.context()["join_rejections"]["invalid_callback"], 1)

    def test_torn(self):
        self.put(0, self.nmx)
        path = self.put(1, self.fb)
        raw = path.read_bytes()
        for bad in (raw[:10], raw[:-1], raw[:64]+bytes(8)+raw[72:], bytes(4)+raw[4:]):
            path.write_bytes(bad)
            ctx = self.context()
            self.assertEqual(ctx["nmx_fb_join"]["status"], "UNVERIFIED")
            self.assertTrue(ctx["join_rejections"])

    def test_capture_excludes_preexisting_flips_and_epoch_changes(self):
        for i, record in enumerate((self.nmx, self.fb)):
            path = self.put(i, record)
            path.with_name("T0-" + path.name).write_bytes(path.read_bytes())
        ctx = self.context()
        self.assertEqual(ctx["nmx_fb_join"]["matches"], [])
        self.assertEqual(ctx["ring_coverage"]["nmxaccel_present_join_v2"]["produced"], 0)
        self.put(0, self.nmx, [2, 124, 78, *self.nmx[3:]])
        self.put(1, self.fb, [2, 124, 3, 8, 1, 1, 1, 2048])
        self.assertEqual([r["cookie"] for r in self.context()["nmx_fb_join"]["matches"]], [124])
        self.put(1, self.fb, [2, 124, 3, 8, 1, 1, 1, 2048], epoch=43)
        ctx = self.context()
        self.assertEqual(ctx["nmx_fb_join"]["matches"], [])
        self.assertEqual(ctx["join_rejections"]["intelxefb_present_join_v2_reset"], 1)

    def test_independent_clocks_and_ambiguity(self):
        for start, wake in ((1100, 20), (20, 1100)):
            gpu, irq, wait = ([0]*32 for _ in range(3))
            for serial, row in enumerate((gpu, irq, wait), 1):
                row[0], row[2] = serial, 1 << 32
                row[20:23] = [0, 1, 0]
            gpu[23], gpu[30], gpu[31] = 12, 1000000, 0xfffffff0
            gpu[16:20] = [start-16+i for i in range(4)]
            irq[1], irq[23], irq[24] = 1000000, 11, 1
            wait[23], wait[24] = 13, 8
            wait[9:14] = [100, *[irq[1]+wake*1000+i for i in range(4)]]
            self.put(3, gpu, irq, wait)
            a, b = self.context()["completion_segments"]
            self.assertEqual((a["submit_to_start_us"], b["observed_to_resume_us"]), (start, wake))
            gpu[24], irq[24] = 4, 2
            self.put(3, gpu, irq, wait)
            self.assertFalse(self.context()["completion_segments"])

    def test_import_collect_exec(self):
        producer, consumer = (3 << 32) | 2, (4 << 32) | 1
        a = [1, 10, 8, 15, 7, 14, 0, 0, producer, 0, 5, 6, 2, 3, 99, 0, 0, 0, 1, 1]
        b = [2, 20, 9, 0, 0, 14, 0, 0, producer, 0, 5, 6, 2, 3, 99, 0, 0, 0, 2, 0]
        c = [3, 15, 9, 0, 0, 0, 0, 0, 0, consumer, 5, 0, 0, 0, 0, 1, 4, 0, 3, 0]
        self.put(2, a, b, c)
        self.assertEqual(self.context()["surface_fence_join"]["status"], "VERIFIED")
        for index in (5, 10, 11, 12, 13, 14):
            stale = b.copy()
            stale[index] += 1
            self.put(2, a, stale, c)
            self.assertFalse(self.context()["surface_fence_join"]["matches"])
        self.put(2, a, b, c)
        self.put(3, [1]+[0]*31, epoch=43)
        self.assertFalse(self.context()["surface_fence_join"]["matches"])

    def test_v2_join_module_reexports(self):
        import v2_join
        for sym in ("V2_HEADER", "V2_ROWS", "read_v2", "completion_segments", "join_v2"):
            self.assertIs(getattr(trace, sym), getattr(v2_join, sym))
