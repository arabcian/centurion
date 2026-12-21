"""Mock Portage; never actually install packages from a regression test."""
import pathlib
import subprocess
import unittest

SCRIPT = pathlib.Path(__file__).resolve().parent.parent / 'lpm-collect.sh'
if not SCRIPT.is_file():
    SCRIPT = pathlib.Path(__file__).with_name('lpm-collect.sh')
FUNCTIONS = SCRIPT.read_text().split('# BEGIN GENTOO DEPS\n', 1)[1].split('# END GENTOO DEPS', 1)[0]


def shell(body):
    return subprocess.run(['bash', '-c', 'set -u\n' + FUNCTIONS + '\n' + body],
                          capture_output=True, text=True)


class Dependencies(unittest.TestCase):
    def test_missing_only_and_deduplicated(self):
        r = shell("""have() { [[ $1 != timeout && $1 != mktemp && $1 != iasl ]]; }
gentoo_dependency_plan AuthenticAMD 0""")
        self.assertEqual(r.stdout.splitlines(), ['sys-apps/coreutils', 'sys-power/iasl'])

    def test_cpu_and_tuning_scope(self):
        r = shell('have() { return 1; }; gentoo_dependency_plan AuthenticAMD 0')
        self.assertIn('sys-power/RyzenAdj', r.stdout)
        self.assertIn('sys-apps/msr-tools', r.stdout)
        self.assertNotIn('systemd', r.stdout)
        self.assertNotIn('nvidia', r.stdout)
        intel = shell('have() { return 1; }; gentoo_dependency_plan GenuineIntel 0')
        self.assertNotIn('RyzenAdj', intel.stdout)
        tuning = shell('have() { return 1; }; gentoo_dependency_plan AuthenticAMD 1')
        self.assertNotIn('iasl', tuning.stdout)
        self.assertNotIn('msr-tools', tuning.stdout)
        self.assertIn('sys-apps/ethtool', tuning.stdout)

    def simulate(self, mode, root=True, tty=True, gentoo=True):
        return shell(f"""
is_gentoo() {{ return {0 if gentoo else 1}; }}
collector_is_root() {{ return {0 if root else 1}; }}
collector_is_interactive() {{ return {0 if tty else 1}; }}
installed=0
have() {{ [[ $1 != iasl || $installed == 1 ]]; }}
emerge() {{ printf 'MOCK %s\\n' "$*"; installed=1; }}
gentoo_dependencies {mode} 0
""")

    def test_interactive_requires_portage_prompt(self):
        r = self.simulate('auto')
        self.assertEqual(r.returncode, 0)
        self.assertIn('MOCK --ignore-default-opts --oneshot --noreplace --autounmask=n --ask sys-power/iasl', r.stdout)

    def test_explicit_opt_in(self):
        r = self.simulate('yes', tty=False)
        self.assertEqual(r.returncode, 0)
        self.assertIn('--ask=n sys-power/iasl', r.stdout)

    def test_no_unexpected_install(self):
        for args in [('skip', True, True, True), ('auto', True, False, True),
                     ('auto', False, True, True), ('auto', True, True, False)]:
            with self.subTest(args=args):
                r = self.simulate(*args)
                self.assertEqual(r.returncode, 0)
                self.assertNotIn('MOCK', r.stdout)
        r = self.simulate('yes', root=False)
        self.assertNotEqual(r.returncode, 0)
        self.assertNotIn('MOCK', r.stdout)

    def test_install_failure(self):
        prefix = """is_gentoo() { return 0; }
collector_is_root() { return 0; }
collector_is_interactive() { return 0; }
have() { [[ $1 != iasl ]]; }
emerge() { return 1; }
"""
        self.assertEqual(shell(prefix + 'gentoo_dependencies auto 0').returncode, 0)
        self.assertNotEqual(shell(prefix + 'gentoo_dependencies yes 0').returncode, 0)


if __name__ == '__main__':
    unittest.main()
