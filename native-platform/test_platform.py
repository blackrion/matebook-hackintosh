# SPDX-License-Identifier: MIT
import unittest

from power.power_audit import CHILDREN, CLASS, NAME, correlate, delta, devices, driver
from scripts.ledger import classify, loaded, rules


class TestPlatform(unittest.TestCase):
    def test_usb_by_location_not_label(self):
        node = {CLASS: "IOUSBHostDevice", NAME: "Receiver", "idVendor": 0x046d,
                "idProduct": 0xc539, "locationID": 0x14300000,
                CHILDREN: [{CLASS: "IOUSBHostInterface", "bInterfaceClass": 3,
                            CHILDREN: [{CLASS: "AppleUserHIDDevice"}]}]}
        _, usb = devices([{NAME: "HS04", CHILDREN: [node, dict(node, locationID=0x14200000)]}])
        line = "id=501 level=255 0x4=USB description=com.apple.usb.externaldevice.14300000 owner=Receiver"
        hit = correlate(line, usb)[0]["device"]
        self.assertEqual((hit["port"], hit["vid_pid"]), ("HS04@", "046d:c539"))
        self.assertEqual(hit["interfaces"][0]["drivers"][0]["service"], "AppleUserHIDDevice")
        self.assertEqual(hit["selective_suspend"], "unknown")
        for candidates in ([], usb * 2):
            self.assertIsNone(correlate(line, candidates)[0]["device"])
        self.assertIsNone(correlate("id=504 0x4=USB owner=Receiver", usb)[0]["device"])

    def test_pci_defaults_not_states(self):
        pci, _ = devices([{CLASS: "IOPCIDevice", "vendor-id": b"\x86\x80\0\0",
                           "pci-aspm-default": 2, CHILDREN: [{CLASS: "IOPCIEDeviceWrapper",
                           CHILDREN: [{CLASS: "AirportItlwm", "CFBundleIdentifier": "com.zxystd.AirportItlwm"}]}]}])
        self.assertEqual(pci[0]["vid_did"], "8086:????")
        self.assertIsNone(pci[0]["pm"])
        self.assertEqual(pci[0]["exposed"], {"pci-aspm-default": 2})
        self.assertEqual(pci[0]["services"][1]["origin"], "third-party")

    def test_missing_and_reset_not_zero(self):
        diff = delta({"pc3": 5, "pc6": 0, "pc8": 4}, {"pc3": 2, "pc6": 0, "pc8": 7})
        self.assertEqual([diff[k] for k in ("pc2", "pc3", "pc6", "pc8")], [None, None, 0, 3])

    def test_bundle_identity(self):
        self.assertEqual(driver({CLASS: "ApplePS2Keyboard", "CFBundleIdentifier": "vendor.ps2"})["origin"],
                         "third-party")
        sample = "1 2 0 0 0 com.apple.driver.X (1)\n2 1 0 0 0 com.appleFake.X (1.1)"
        self.assertEqual(loaded(sample), {"com.appleFake.X": "1.1"})
        self.assertEqual(classify(loaded(sample), rules())["counts"], {"?": 1})
        with self.assertRaises(ValueError):
            loaded("2 incomplete")

    def test_baseline(self):
        mapping = rules()
        self.assertEqual(mapping["com.nullmoth.NMXAccel"][0], "A")
        self.assertEqual(mapping["ssdt/SSDT-TPDX.dsl"][0], "B")
        self.assertEqual(mapping["sleep-lab/SSDT-LIDWAKE.dsl"][0], "C")
