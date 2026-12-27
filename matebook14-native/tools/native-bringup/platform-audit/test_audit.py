"""Offline checks, no dependency on live IORegistry values."""
import unittest

import audit


class AuditTest(unittest.TestCase):
    def test_rates(self):
        a = dict(t=1, vbl=20, trace=dict(pipe="0", epoch="1", flip_n="5"), pc={})
        b = dict(t=3, vbl=260, trace=dict(pipe="0", epoch="1", flip_n="45"), pc={})
        r = audit.rates(a, b)
        self.assertEqual((r["vblank_irq_hz"], r["flip_n_hz"]), (120, 20))
        self.assertIsNone(r["pc_delta"]["pc3"])
        b["trace"]["epoch"] = "2"
        self.assertIsNone(audit.rates(a, b)["flip_n_hz"])
        self.assertIsNone(audit.delta(2, 1))

    def test_schema(self):
        node = dict(id=1, path="/x", properties={}, children=[], **{"class": "x"})
        pc = dict.fromkeys(audit.PC, "0")
        sample = dict(t=1, vbl=1, pc=pc, gt=dict(rc6_valid="1", rc6_raw="0"),
                      trace=dict(epoch="1", pipe="0", flip_n="0", last_hw_frame="0"))
        samples = [sample, dict(sample, t=2)]
        drivers = dict(AppleIntelLpssI2C={}, AppleIntelLpssI2CController={}, trackpad={})
        report = dict(schema=1, started="now", build="25G342", samples=samples,
                      rates=audit.rates(*samples), registry={k: [node] for k in audit.GROUPS},
                      lpss=dict(system=drivers, kdk=drivers), kexts=[["x", "1"]],
                      cpu={"kern.sched": "dualq", "hw.logicalcpu": "16", "hw.nperflevels": "2"},
                      pm=dict(settings="", assertions=[], recent_wakes=[], by_device={}),
                      display={"debug.intelxefb_psr_stats": dict(reason="off", psr2_reason="off"),
                               "debug.intelxefb_dmc_stats": dict(dc_reason="off")},
                      counters=dict(power_cstate=dict(pc, p_pkg_mw=1, p_ia_mw=1, p_gt_mw=0),
                                    display_120hz=dict(effective_depth=1, two_surfaces=0, vbl_miss=0),
                                    color_panel=dict(psr_enabled=0, psr2_ready=1, fbc=0, dmc_ver="2.23"),
                                    sched_io=dict(bg_e=0, bg_p=0, fg_p=0, fg_e=0,
                                                  hc_boost=0, sleep_disabled=1)))
        audit.validate(report)
        for obj, key in [(report["registry"], "input"), (report["pm"], "recent_wakes"),
                         (report["counters"]["power_cstate"], "pc9"), (sample, "vbl")]:
            value = obj.pop(key)
            with self.assertRaises(ValueError):
                audit.validate(report)
            obj[key] = value


if __name__ == "__main__":
    unittest.main()
