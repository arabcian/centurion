"""Regression checks for the December audit; never invoke real hardware or root."""
import pathlib
import re
import subprocess
import unittest
import xml.etree.ElementTree as ET

ROOT = pathlib.Path(__file__).resolve().parents[1]


def read(path):
    return (ROOT / path).read_text()


class Security(unittest.TestCase):
    def test_boot_guard_arm_failure_blocks_watcher(self):
        # dash (/bin/sh on Debian and Ubuntu) takes no function name with a hyphen: the double has its own.
        source = read("packaging/openrc/centurion-boot-guard").replace("start-stop-daemon --start", "fake_daemon --start")
        self.assertIn("fake_daemon --start", source)
        fixture = r'''
ebegin() { :; }
eend() { return "$1"; }
fake_guard() { [ "$1" = arm ] && return "$ARM_RESULT"; return 99; }
fake_daemon() { echo "watcher"; return 0; }
'''
        for code in (0, 1, 2):
            script = source + fixture + f'\nGUARD=fake_guard\nARM_RESULT={code}\nstart\n'
            result = subprocess.run(["sh", "-c", script], text=True, capture_output=True)
            self.assertEqual(result.returncode, int(code != 0))
            self.assertEqual("watcher" in result.stdout, code == 0)

    def test_systemd_boot_presets_require_guard(self):
        for name in ("centurion-tune", "nvcurve-autoload", "centurion-intel-uv", "centurion-intel-uv-daemon", "centurion-calibrate-boot"):
            source = read("packaging/systemd/" + name + ".service")
            self.assertIn("Requires=centurion-boot-guard.service", source)
            self.assertRegex(source, r"(?m)^After=.*centurion-boot-guard\.service")

    def test_precise_pause_reasons(self):
        for name in ("centurion-tune", "nvcurve-autoload", "centurion-intel-uv", "centurion-intel-uv-daemon"):
            source = read("packaging/openrc/" + name)
            self.assertIn("check 2>&1", source)
            self.assertIn('ewarn "${reason:-', source)

    def test_netguard_supervision_and_capability_boundary(self):
        source = read("packaging/openrc/centurion-netguard")
        self.assertIn('supervisor="supervise-daemon"', source)
        self.assertIn('supervise-daemon "${RC_SVCNAME}" --signal HUP', source)
        self.assertIn('no_new_privs="yes"', source)
        max_restarts = int(re.search(r"^respawn_max=(\d+)$", source, re.M)[1])
        delay = int(re.search(r"^respawn_delay=(\d+)$", source, re.M)[1])
        period = int(re.search(r"^respawn_period=(\d+)$", source, re.M)[1])
        self.assertGreater(max_restarts, 0)
        self.assertGreater(period, (max_restarts + 1) * delay)
        dropped = set(re.search(r'^capabilities="([^"]+)"$', source, re.M)[1].split(","))
        self.assertTrue({"!cap_sys_admin", "!cap_sys_module", "!cap_sys_rawio", "!cap_setpcap"} <= dropped)
        systemd = read("packaging/systemd/centurion-netguard.service")
        kept = re.search(r"^CapabilityBoundingSet=(.+)$", systemd, re.M)[1].lower().split()
        self.assertFalse({"!" + cap for cap in kept} & dropped)

    def test_sensitive_actions_are_uncached(self):
        rules = read("packaging/polkit/49-centurion.rules")
        policy = ET.fromstring(read("packaging/polkit/com.centurion.policy"))
        for name in ("firmware.write", "backup", "sysadmin.config", "tune.admin"):
            action = policy.find(f"./action[@id='com.centurion.{name}']")
            self.assertIsNotNone(action)
            self.assertEqual(action.findtext("defaults/allow_active"), "auth_admin")
        for action in policy.findall("action"):
            self.assertIn('"' + action.attrib["id"] + '"', rules)

    def test_password_is_kept_only_for_the_two_runtime_actions(self):
        """polkit must not keep an answer that depends on a variable of the action, and never a broader one than these."""
        rules = re.sub(r"/\*.*?\*/|//[^\n]*", "", read("packaging/polkit/49-centurion.rules"), flags=re.S)
        kept = "function keptPassword(subject) {\n    return adminAtConsole(subject) ? polkit.Result.AUTH_ADMIN_KEEP : polkit.Result.AUTH_ADMIN;\n}"
        self.assertIn(kept, rules)
        self.assertEqual(rules.count("AUTH_ADMIN_KEEP"), 1)
        uses = [line.strip() for line in rules.replace(kept, "").splitlines() if "keptPassword" in line]
        self.assertEqual(uses, ["if (action.id === NETGUARD_ACTION || action.id === SYSADMIN_ACTION) { return keptPassword(subject); }"])
        policy = ET.fromstring(read("packaging/polkit/com.centurion.policy"))
        for name in ("netguard", "sysadmin"):
            defaults = policy.find(f"./action[@id='com.centurion.{name}']/defaults")
            self.assertEqual([defaults.findtext(k) for k in ("allow_any", "allow_inactive", "allow_active")], ["auth_admin", "auth_admin", "auth_admin_keep"])
            self.assertIn("unlock::borrowed_password()", read(f"crates/centurion-helpers/src/bin/{name}-helper.rs"))


if __name__ == "__main__":
    unittest.main()
