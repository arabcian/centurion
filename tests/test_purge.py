#!/usr/bin/env python3
"""centurion-purge deletes only what was chosen, by group, tool or kind, inside a directory that stands for /.

    python3 tests/test_purge.py
"""
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

SCRIPT = Path(__file__).resolve().parents[1] / 'packaging/centurion-purge'
FILES = [  # path, group
    ('etc/nvcurve/profiles/quiet.json', 'gpu-curves'),
    ('etc/centurion/tune-boot.json', 'boot-presets'),
    ('etc/centurion/netguard.json', 'network-rules'),
    ('var/lib/centurion/traffic.json', 'network-traffic'),
    ('var/lib/centurion/calibrate-resume.json', 'calibration'),
    ('var/lib/centurion/boot-guard.json', 'boot-guard'),
    ('var/lib/centurion/flight.ring', 'boot-history'),
    ('var/lib/centurion/pstore/1/dmesg.txt', 'crash-logs'),
    ('var/lib/centurion/not-known-yet.json', 'system-other'),
    ('var/log/centurion/connections.log.1', 'network-logs'),
    ('var/log/centurion/writes.log', 'write-log'),
    ('var/cache/nvcurve/snapshots/a.json', 'gpu-snapshots'),
    ('home/a b/.config/centurion/gui.ini', 'window'),
    ('home/a b/.config/centurion/scenes/x.json', 'scenes'),
    ('home/a b/.local/state/centurion/game-sessions.jsonl', 'games'),
    ('home/a b/.local/state/centurion/kernel.log', 'health-logs'),
    ('home/a b/.local/share/centurion/incident-notes.json', 'notes'),
    ('home/a b/.local/share/centurion/new thing', 'user-other'),
    ('home/a b/.cache/centurion/panel.json', 'user-cache'),
]
BIOS = 'var/lib/centurion/AodSetupRpl-0000000001-000000001.bin'


class Purge(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        for name in [f for f, _ in FILES] + [BIOS, 'home/a b/.config/other/keep']:
            path = self.root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text('x')

    def run_purge(self, *args):
        env = {'PATH': os.environ['PATH'], 'HOME': str(self.root / 'home/a b'), 'CENTURION_PURGE_ROOT': str(self.root)}
        return subprocess.run(['bash', str(SCRIPT), *args], env=env, stdin=subprocess.DEVNULL, capture_output=True, text=True)

    def left(self):
        self.assertTrue((self.root / BIOS).exists(), 'the BIOS backup is gone')
        self.assertTrue((self.root / 'home/a b/.config/other/keep').exists())
        return {group for name, group in FILES if (self.root / name).exists()}

    ALL = {group for _, group in FILES}

    def deleted(self, *args):
        done = self.run_purge(*args, '--yes')
        self.assertEqual(done.returncode, 0, done.stderr)
        return self.ALL - self.left()

    def test_list_names_every_group(self):
        out = self.run_purge('--list').stdout
        self.assertEqual({line.split()[0] for line in out.splitlines()[2:]}, self.ALL)

    def test_by_kind(self):
        self.assertEqual(self.deleted('--delete', 'logs'), {'network-logs', 'crash-logs', 'write-log', 'health-logs'})

    def test_by_tool(self):
        self.assertEqual(self.deleted('--delete', 'network,scenes'), {'network-logs', 'network-rules', 'network-traffic', 'scenes'})

    def test_keep_wins(self):
        self.assertEqual(self.deleted('--delete', 'all', '--keep', 'settings,games'),
                         self.ALL - {'gpu-curves', 'boot-presets', 'network-rules', 'window', 'scenes', 'games'})

    def test_all(self):
        self.assertEqual(self.deleted('--delete', 'all'), self.ALL)

    def test_nothing_goes_unasked(self):
        for args, code in (((), 2), (('--yes',), 2), (('--delete', 'all'), 2), (('--delete', 'histroy', '--yes'), 2),
                           (('--delete', 'all', '--keep', 'gmaes', '--yes'), 2), (('--delete', '--yes'), 2),
                           (('--delete', 'all', '--dry-run'), 0)):
            self.assertEqual(self.run_purge(*args).returncode, code, args)
            self.assertEqual(self.left(), self.ALL, args)

    def test_a_link_is_removed_not_followed(self):
        target = self.root / 'elsewhere'
        target.mkdir()
        (target / 'f').write_text('x')
        (self.root / 'var/lib/centurion/config-backups').symlink_to(target)
        self.deleted('--delete', 'settings-backups')
        self.assertFalse((self.root / 'var/lib/centurion/config-backups').is_symlink())
        self.assertTrue((target / 'f').exists())


if __name__ == '__main__':
    unittest.main()
