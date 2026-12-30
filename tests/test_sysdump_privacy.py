#!/usr/bin/env python3
"""centurion-sysdump.py leaves out what identifies the computer: the file is made to be sent to somebody."""
import importlib.util
import unittest
from pathlib import Path

spec = importlib.util.spec_from_file_location("sysdump", Path(__file__).resolve().parents[1] / "centurion-sysdump.py")
d = importlib.util.module_from_spec(spec)
spec.loader.exec_module(d)

MAC = "a4:b1:c2:d3:e4:f5"
UUID = "3f1c9d2e-1a2b-4c3d-8e9f-0123456789ab"


class Privacy(unittest.TestCase):
    def test_names(self):
        for n in ("address", "macaddress", "addresses", "perm_address", "wwid", "nguid", "eui", "board_asset_tag", "chassis_asset_tag",
                  "product_serial", "subsysnqn", "phys_port_id"):
            self.assertRegex(n, d.DENY_NAMES, n)
        for n in ("scaling_max_freq", "power_mode", "address_bits", "model", "swappiness"):
            self.assertNotRegex(n, d.DENY_NAMES, n)

    def test_values_and_paths(self):
        text = d.hide(f"{MAC} {MAC.replace(':', '-')} {UUID} enxa4b1c2d3e4f5 my-laptop 5400000", "my-laptop")
        self.assertEqual(text, "<mac> <mac> <uuid> enx<mac> <host> 5400000")
        self.assertEqual(d.hide(f"/sys/fs/btrfs/{UUID}/label", "x"), "/sys/fs/btrfs/<uuid>/label")
        wmi = f"/sys/devices/platform/PNP0C14:00/wmi_bus/wmi_bus-PNP0C14:00/{UUID}/setable"
        self.assertEqual(d.hide(wmi, "x"), wmi)  # the same on every machine of a model, and what the dump is for

    def test_cmdline(self):
        line = f"BOOT_IMAGE=/vmlinuz root=UUID={UUID} ro cryptdevice=/dev/sda2:secret-name rd.luks.name={UUID}=home ip=10.0.0.5::10.0.0.1 amd_pstate=active quiet"
        self.assertEqual(d.clean_cmdline(line, "x"),
                         "BOOT_IMAGE=<hidden> root=<hidden> ro cryptdevice=<hidden> rd.luks.name=<hidden> ip=<hidden> amd_pstate=active quiet")


if __name__ == "__main__":
    unittest.main()
