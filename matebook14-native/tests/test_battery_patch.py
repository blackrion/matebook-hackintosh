"""Exercise the patched upstream code without loading a kext."""
import importlib.util
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch

HERE = Path(__file__).resolve().parents[1] / "drivers/integrations/battery"
SPEC = importlib.util.spec_from_file_location("battery_build", HERE / "build_battery.py")
battery = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(battery)


class BatteryPatch(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        env = patch.dict(os.environ)
        env.start()
        cls.addClassCleanup(env.stop)
        battery.prepare(battery.OUT)
        tmp = tempfile.TemporaryDirectory(dir=battery.OUT)
        cls.addClassCleanup(tmp.cleanup)
        cls.work = Path(tmp.name)
        src_input = battery.source()
        if src_input.exists():
            cls.src = battery.stage(src_input, cls.work / "tree")
            cls.acpi = (cls.src / "ACPIBattery.cpp").read_text()
        else:
            cls.src = None
            cls.acpi = None

    def _require_source(self):
        if self.src is None:
            self.skipTest("VirtualSMC source archive not present; set BATTERY_SDK or stage under .devtools/prebuilt/battery")

    def test_lock_and_apply(self):
        self.assertFalse((HERE / "lock.json").exists())
        self.assertEqual(battery.LOCK["version"], battery.DEPS_LOCK["VirtualSMC"]["revision"])
        self.assertEqual(battery.sha(battery.PATCH), battery.LOCK["patch_sha256"])
        battery.run("git", "apply", "--stat", battery.PATCH)
        self._require_source()
        battery.run("git", "apply", "--reverse", "--unidiff-zero", "--check", battery.PATCH, cwd=self.src.parents[1])
        with self.assertRaisesRegex(ValueError, "source tree mismatch"):
            battery.stage(self.src.parents[1], self.work / "already-patched")
        with patch.dict(battery.LOCK, patch_sha256="0" * 64):
            with self.assertRaisesRegex(ValueError, "patch checksum"):
                battery.stage(battery.source(), self.work / "bad")

    def test_minutes(self):
        self._require_source()
        # Compile the actual helper and both decision blocks, including hardware overrides.
        src = self.acpi
        helper = src[src.index("static uint32_t batteryMinutes"):src.index("bool ACPIBattery::updateRealTimeStatus")]
        empty = src[src.index("// Remaining capacity"):src.index("if (!st.presentVoltage")]
        full = src[src.index("if (!measuredRate", src.index("st.batteryIsFull = false;", src.index("// Remaining capacity"))):]
        full = full[:full.index("st.signedPresentRate")]
        host = self.work / "minutes"
        code = """
#include <cassert>
#include <cstdint>
#define SYSLOG(...)
struct BatteryInfo {
    static constexpr uint32_t ValueMax = 0x80000000, ValueUnknown = UINT32_MAX;
};
""" + helper + """
struct State {
    uint32_t remainingCapacity, presentRate, averageRate, lastFullChargeCapacity;
    uint32_t averageTimeToEmptyHW = 22, timeToFullHW = 11;
    uint32_t averageTimeToEmpty = 0, runTimeToEmpty = 0, timeToFull = 0;
};
State sample(State st, bool measuredRate, unsigned supplementConfig = 0) {
    constexpr unsigned BSSTimeToEmpty = 0, BSSTimeToFull = 1;
""" + empty + full + """
    return st;
}
int main() {
    assert(uint16_t(4840 * 60) == 28256);
    for (uint32_t rate : {0U, 0x80000000U, UINT32_MAX}) {
        assert(batteryMinutes(4840, rate) == UINT16_MAX);
    }
    assert(batteryMinutes(65534, 60) == 65534);
    assert(batteryMinutes(65535, 60) == UINT16_MAX);
    assert(batteryMinutes(65536, 60) == UINT16_MAX);
    assert(batteryMinutes(100000000, 100000000) == 60);
    assert(batteryMinutes(UINT32_MAX, 1) == UINT16_MAX);
    auto st = sample({4840, 0, 0, 6000}, false);
    assert(st.averageTimeToEmpty == 65535 && st.runTimeToEmpty == 65535 && st.timeToFull == 65535);
    st = sample({4840, 200, 300, 6000}, false, 3);
    assert(st.averageTimeToEmpty == 65535 && st.runTimeToEmpty == 65535 && st.timeToFull == 65535);
    st = sample({4840, 1200, 1000, 6000}, true);
    assert(st.runTimeToEmpty == 242 && st.averageTimeToEmpty == 290 && st.timeToFull == 69);
    st = sample({4840, 1200, 1000, 6000}, true, 3);
    assert(st.averageTimeToEmpty == 22 && st.timeToFull == 11);
    st = sample({0, 0, 0, 6000}, false);
    assert(st.remainingCapacity == 1 && st.runTimeToEmpty == 1 && st.averageTimeToEmpty == 1);
}
"""
        subprocess.run(["clang++", "-std=c++17", "-include", "initializer_list", "-x", "c++",
                        "-", "-o", host], input=code, text=True, check=True)
        battery.run(host)
        self.assertLess(src.index("const bool measuredRate"), src.index("const auto estimate"))
        self.assertIn("st.remainingCapacity <= st.designCapacityLow || st.runTimeToEmpty < 5", src)

    def test_capacity_history(self):
        self._require_source()
        src = self.acpi
        helper = src[src.index("static uint32_t batteryMinutes"):src.index("bool ACPIBattery::updateRealTimeStatus")]
        update = src[src.index("// A capacity delta"):src.index("if (!st.presentVoltage")]
        full = src[src.index("if (!measuredRate", src.index("if (!st.presentVoltage")):]
        full = full[:full.index("st.signedPresentRate")]
        code = """
#include <cassert>
#include <cstdint>
#define SYSLOG(...)
struct BatteryInfo {
    static constexpr uint32_t ValueMax = 0x80000000, ValueUnknown = UINT32_MAX;
};
""" + helper + """
struct State {
    uint32_t remainingCapacity = 0, lastRemainingCapacity = 0, lastFullChargeCapacity = 6000;
    uint32_t averageTimeToEmptyHW = 22, timeToFullHW = 11;
    uint32_t presentRate = 0, averageRate = 0, signedAverageRateHW = 0;
    uint32_t runTimeToEmpty = 0, averageTimeToEmpty = 0, timeToFull = 0;
    bool previousCapacityValid = false;
};
void poll(State &st, uint32_t capacity, uint32_t rate = 0, bool quickPoll = false) {
    constexpr unsigned BSSTimeToEmpty = 0, BSSTimeToFull = 1, BSSAverageRate = 2;
    constexpr unsigned QuickPollInterval = 1000, NormalPollInterval = 60000, AverageBoundPercent = 25;
    unsigned supplementConfig = 0;
    st.remainingCapacity = capacity;
    st.presentRate = rate;
""" + update + full + """
}
int main() {
    State st;
    poll(st, 4840);
    assert(st.presentRate == 0 && st.averageRate == 0);
    poll(st, 4830);
    assert(st.presentRate == 600 && st.runTimeToEmpty == UINT16_MAX);
    poll(st, UINT32_MAX, 1000);
    assert(st.remainingCapacity == 4830 && st.runTimeToEmpty == UINT16_MAX);
    assert(st.averageTimeToEmpty == UINT16_MAX && st.timeToFull == UINT16_MAX);
    poll(st, UINT32_MAX);
    assert(st.remainingCapacity == 4830 && st.presentRate == 0);
    poll(st, 4820);
    assert(st.presentRate == 0);
    poll(st, 4811, 0, true);
    assert(st.presentRate == 32400);
    poll(st, 4801, 0, true);
    assert(st.presentRate == 0 && st.averageRate == 0);
    poll(st, 0);
    assert(st.remainingCapacity == 1 && st.runTimeToEmpty == 1);
    poll(st, 10);
    assert(st.presentRate == 0);
    State cold;
    poll(cold, UINT32_MAX);
    assert(cold.remainingCapacity == 1 && cold.runTimeToEmpty == 1);
    poll(cold, 100);
    assert(cold.presentRate == 0);
    poll(cold, 100 + (1U << 30) + 1);
    assert(cold.presentRate == 0);
}
"""
        host = self.work / "history"
        subprocess.run(["clang++", "-std=c++17", "-x", "c++", "-", "-o", host],
                       input=code, text=True, check=True)
        battery.run(host)

    def test_adapter_and_voltage(self):
        self._require_source()
        keys = (self.src / "KeyImplementations.cpp").read_text()
        acid = keys[keys.index("ACID::"):keys.index("ACIN::")]
        self.assertIn("memset(data, 0, size)", acid)
        self.assertNotIn("data[", acid)
        self.assertIn("externalPowerConnected()", keys[keys.index("ACIN::"):keys.index("B0AC::")])
        plugin = (self.src / "SMCBatteryManager.cpp").read_text()
        for key in ("KeyACIN", "KeyACEN", "KeyACID"):
            self.assertIn("addKey(" + key, plugin)
        self.assertIn("valueWithUint16(0, new CHBV)", plugin)
        self.assertIn("chargingVoltage {0}", (self.src / "BatteryManagerState.hpp").read_text())
        self.assertLess(self.acpi.index("st.chargingVoltage = 0"), self.acpi.index("st.chargingVoltage = res"))
        self.assertIn("state.chargingVoltage", keys)
        # Preprocess the registration block so a disabled #if 0 cannot pass.
        block = plugin[plugin.index("VirtualSMCAPI::addKey(KeyCHBI"):plugin.index("qsort(")]
        active = subprocess.run(["clang++", "-E", "-P", "-x", "c++", "-"],
                                input=block, text=True, check=True, capture_output=True).stdout
        self.assertEqual(active.count("addKey(KeyBC1V"), 1)
        self.assertIn(
            "if (getKernelVersion() >= KernelVersion::BigSur) { "
            "for (size_t i = 0; i < batCount; i++) { "
            "VirtualSMCAPI::addKey(KeyBC1V(i + 1), vsmcPlugin.data, VirtualSMCAPI::valueWithUint16(0));",
            " ".join(active.split()),
        )
        self.assertNotRegex(acid, r"\b(?:60|0x3[cC])\b")
        bus = (self.src / "SMCSMBusController.cpp").read_text()
        self.assertNotIn("defaultBatteryCellVoltage", bus + plugin)
        self.assertNotRegex(plugin + bus + acid, r"\b(?:16000|8000)\b")
        cells = bus[bus.index("case kBReadCellVoltage1Cmd"):bus.index("case kBCurrentCmd")]
        self.assertEqual(cells.count("case kBReadCellVoltage"), 4)
        self.assertIn("setReceiveData(transaction, 0);", cells)
        self.assertIn("transaction->status = kIOSMBusStatusOK;", bus)
        self.assertIn("transaction->receiveDataCount = sizeof(uint16_t);", bus)
