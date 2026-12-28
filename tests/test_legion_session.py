#!/usr/bin/env python3
"""tools/legion_session.py against a made-up trial journal; no GPU, no root."""
import importlib.util
import json
import os
import tempfile
import threading
import time
import unittest
from pathlib import Path
from unittest import mock

spec = importlib.util.spec_from_file_location("legion_session", Path(__file__).parents[1] / "tools/legion_session.py")
ls = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ls)
ID = "11111111-2222-3333-4444-555555555555"


class Session(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.dir = Path(tmp.name)
        for p in (mock.patch.object(ls, "RUN", self.dir), mock.patch.object(ls, "out_dir", lambda: self.dir),
                  mock.patch.object(ls, "LATE_MS", 200)):
            p.start()
            self.addCleanup(p.stop)

    def journal(self, state, deadline, **more):
        tmp = self.dir / "new"
        tmp.write_text(json.dumps({"request_id": ID, "state": state, "deadline_ms": deadline, **more}))
        os.replace(tmp, self.dir / ls.JOURNAL)

    def follow(self, *steps, kill=None):
        def write():
            for pause, state, deadline in steps:
                time.sleep(pause)
                self.journal(state, deadline)
        t = threading.Thread(target=write)
        t.start()
        code = ls.trial(kill, 0, 5)
        t.join()
        return code

    def test_expiry_is_restored(self):
        end = ls.boot_ms() + 500
        # Restored about 0.1 s late: far inside this limit, also on a busy machine. The limit itself is tested in verdict().
        with mock.patch.object(ls, "LATE_MS", 3000):
            self.assertEqual(self.follow((0.1, "pending", end), (0.1, "active", end), (0.4, "restored", end)), 0)

    def test_a_trial_that_never_ends_fails(self):
        end = ls.boot_ms() + 300
        self.assertEqual(self.follow((0.1, "active", end)), 1)

    def test_stock_is_only_right_after_a_killed_apply(self):
        v = {"state": "stock", "deadline_ms": 1000}
        self.assertFalse(ls.verdict(v, 1000)[0])
        self.assertTrue(ls.verdict(v, 1000, kill="helper")[0])
        self.assertFalse(ls.verdict({"state": "unknown", "deadline_ms": 1000}, 1000, kill="helper")[0])

    def test_lateness_counts_from_the_resume(self):
        v = {"state": "restored", "deadline_ms": 1000}
        self.assertFalse(ls.verdict(v, 60_000)[0])
        self.assertTrue(ls.verdict(v, 60_000, resumed=59_900)[0])

    def test_last(self):
        self.assertEqual(ls.last(), 1)
        self.journal("restored", ls.boot_ms())
        self.assertEqual(ls.last(), 0)
        self.journal("active", ls.boot_ms() - 5000)
        self.assertEqual(ls.last(), 1)

    def test_kill_spares_the_rollback_worker(self):
        rows = [(10, 0, "nvcurve-root-he", b"/x/nvcurve-root-helper\0"), (11, 0, "nvcurve-root-he", b"/x\0--gpu-trial-worker\0" + ID.encode()),
                (12, ls.user().pw_uid, "centurion", b"centurion\0"), (13, ls.user().pw_uid + 1, "centurion", b"centurion\0")]
        with mock.patch.object(ls, "processes", lambda: iter(rows)), mock.patch.object(ls.os, "kill") as kill:
            ls.kill_now("helper", ID)
            ls.kill_now("gui", ID)
        self.assertEqual([c.args[0] for c in kill.call_args_list], [10, 12])

    def test_snap_and_compare(self):
        def curve(offset):
            return json.dumps({"gpu": "G", "vf_curve": [{"index": 0, "freq_offset_kHz": offset, "domain": "gpu"},
                                                       {"index": 130, "freq_offset_kHz": 0, "domain": "memory"}]})
        for name, offset in (("a", 0), ("b", 0), ("c", -30000)):
            with mock.patch.object(ls, "command", lambda *argv, o=offset: curve(o) if argv[0] == "nvcurve" else None):
                self.assertEqual(ls.snap(name), 0)
        self.assertEqual(ls.compare("a", "b"), 0)
        self.assertEqual(ls.compare("a", "c"), 1)

    def test_an_unknown_lock_is_never_the_same(self):
        self.assertEqual(ls.lock_record("mem_lock"), "never written this boot")
        curve = json.dumps({"gpu": "G", "vf_curve": []})
        with mock.patch.object(ls, "command", lambda *argv: curve if argv[0] == "nvcurve" else None):
            ls.snap("before")
            (self.dir / "mem_lock_0.json").write_text('{"unknown":true}')
            self.assertEqual(ls.lock_record("mem_lock"), "unknown")
            ls.snap("a")
            ls.snap("b")
            (self.dir / "mem_lock_0.json").write_text('{"min_mhz":null,"max_mhz":null}')
            self.assertEqual(ls.lock_record("mem_lock"), "released")
        self.assertEqual(ls.compare("before", "a"), 1)
        self.assertEqual(ls.compare("a", "b"), 1)

    def test_a_planted_link_is_not_followed(self):
        victim = self.dir / "victim"
        victim.write_text("untouched")
        log = self.dir / "results.log"
        for plant in (log.symlink_to, log.hardlink_to):
            plant(victim)
            with mock.patch.object(ls.os, "fchown") as chown, self.assertRaises(OSError):
                ls.report("x")
            chown.assert_not_called()
            self.assertEqual(victim.read_text(), "untouched")
            log.unlink()
        ls.report("one")
        ls.report("two")
        self.assertEqual(len(log.read_text().splitlines()), 2)
        ls.save("env.txt", "a longer text")
        ls.save("env.txt", "short")
        self.assertEqual((self.dir / "env.txt").read_text(), "short")


if __name__ == "__main__":
    unittest.main()
