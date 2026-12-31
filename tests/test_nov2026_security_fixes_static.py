"""Source guardrails for the 2026-11-19 audit fixes.

These assert that important safety decisions remain wired in. They are NOT a
substitute for cargo test or privileged / hardware integration tests.
"""
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'gui/tests'))
from sourcebody import body  # noqa: E402

def source(relative):
    """The file, and its parts in the folder of the same name."""
    path = ROOT / relative
    return ''.join(p.read_text(encoding='utf-8') for p in [path, *sorted(path.with_suffix('').glob('*.rs'))])

NET = 'crates/centurion-helpers/src/netguard.rs'
TUNE = 'crates/centurion-helpers/src/tune.rs'
TPROF = 'crates/centurion-helpers/src/bin/tune-helper.rs'
UV = 'crates/centurion-helpers/src/intel_uv_daemon.rs'
UVHELP = 'crates/centurion-helpers/src/bin/intel-uv-helper.rs'
FW = 'crates/centurion-helpers/src/bin/fwattr-helper.rs'
BACKUP = 'crates/centurion-helpers/src/backup.rs'
NV = 'crates/nvcurve/src/hal/vfcurve.rs'


class Audit20261119(unittest.TestCase):
    def test_netguard_root_request_has_a_watchdog(self):
        s = source('crates/centurion-helpers/src/bin/netguard-helper.rs').split('fn main()', 1)[1]
        self.assertLess(s.index('watchdog(120);'), s.index('read_request('))

    def test_intel_msr_policy_is_observed_without_changing_it(self):
        s = source('crates/centurion-helpers/src/intel_uv.rs')
        policy_path = '"/sys/module/msr/parameters/allow_writes"'
        self.assertEqual(s.count(policy_path), 1)
        self.assertIn(f'read_trim(Path::new({policy_path})).ok()', s)

    def test_intel_boot_and_probe_authorization_precedes_dispatch(self):
        s = source(UVHELP)
        guards = s[s.index('let op = obj.get("op")'):s.index('let mut out = match op')]
        self.assertIn('op == Some("boot") && std::env::var_os("PKEXEC_UID").is_some()', guards)
        self.assertRegex(guards, r'(?s)Some\("apply" \| "probe_uv_lock" \| "set_boot" \| "clear_boot"\).*?unlock::refuse')
        self.assertRegex(guards, r'(?s)Some\("apply" \| "reset" \| "probe_uv_lock" \| "boot"\).*?refuse_during_calibration')

    def test_cen01_guard_uses_non_bypass_queue(self):
        s = source(NET)
        self.assertIn('let guard_queue = format!', s)
        # Fail-closed for every application verdict: the Wine guard and the native program block list.
        self.assertIn('if cfg.guarding() { &guard_queue } else { &log_queue }', s)
        self.assertIn('pub fn guarding(&self) -> bool { self.guard || !self.apps.is_empty() }', s)
        self.assertIn('queue num {QUEUE_NUM}\\n', s)

    def test_cen02_queue_opens_before_rules_are_replaced(self):
        s = source(NET)
        run = body(s, 'pub fn run_daemon()')
        self.assertLess(run.index('let queue = match Queue::open()'),
                        run.index('match load_or_degrade(&cfg'))
        self.assertNotIn('nft_remove();', run[:run.index('let queue = match Queue::open()')])

    def test_cen03_writer_keeps_independent_lock_after_timeout(self):
        s = source(TUNE)
        self.assertIn('const FIRMWARE_WRITE_LOCK:', s)
        self.assertIn('libc::flock(file.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB)', s)
        writer = body(s, 'fn forked_firmware_write(')
        self.assertIn('libc::SYS_close_range, 0u32, (lock_fd - 1) as u32, 0u32', writer)
        self.assertIn('libc::SYS_close_range, lock_fd as u32 + 1, u32::MAX, 0u32', writer)
        self.assertLess(writer.index('libc::_exit(libc::EIO)'), writer.index('libc::open(path.as_ptr()'))
        self.assertIn('libc::kill(pid, libc::SIGKILL)', writer)

    def test_cen04_hold_requires_successful_apply_and_reset(self):
        s = source(UVHELP)
        self.assertEqual(s.count('if hold && out["ok"] == true'), 2)
        self.assertIn('apply(&intel_uv::reset_profile())', s)

    def test_cen05_failed_intel_profile_does_not_commit_applied(self):
        s = source(UV)
        self.assertIn('fn fully_applied(', s)
        write = body(s, 'fn apply_and_record(')
        self.assertIn('let applied = fully_applied(&result);', write)
        self.assertIn('if applied { rebase_alarm(&mut self.alarm_saved, p); retry.reset(); } else { retry.failed(&result); }', write)
        # Only a full write in force counts: the scene's profile, and the source of the boot configuration.
        self.assertIn('self.hold_live = self.writes.apply_and_record(p, ', body(s, 'fn serve_scene('))
        boot = body(s, 'if self.writes.apply_and_record(&full, src, ')
        self.assertIn('self.applied = Some(ac);', boot)
        self.assertIn('self.exhausted = self.n >= Self::TRIES || result["state"] == "unknown";', s)

    def test_cen06_restore_tar_nonzero_is_error(self):
        s = source(BACKUP)
        self.assertIn('if tcode != 0 { return Err(format!("tar failed with status {tcode}; restore may be incomplete', s)
        self.assertNotIn('target.is_none() || tcode != 2', s)

    def test_cen07_reload_only_commits_policy_after_nft_transaction(self):
        s = source(NET)
        block = body(s, 'fn reload(g: &mut Guard')
        self.assertLess(block.index('nft_load(&c, log_blocked)'), block.index('g.cfg = c;'))
        self.assertNotIn('std::mem::replace(&mut g.cfg, c)', block)

    def test_cen08_replace_validated_and_rolled_back(self):
        s = source(TPROF)
        # A request that holds as a whole or not at all: nothing is written before every value has passed and the way
        # back is known, and one that does not hold takes everything back.
        block = body(s, 'fn apply_whole(')
        order = ['vet(ask.values', 'if results.iter().any(failed)', 'snapshot_replace(st, &plan, true)', 'trial::start(',
                 'restore_obsolete(st, ask.values)', 'write_rows(st, rows, false, Rule::Whole(&saved)', 'if !ok { return back(st, before,']
        self.assertEqual(sorted(order, key=block.index), order)
        self.assertIn('rollback_replace(st, before, &saved, out)', block)
        self.assertIn('if strict { apply_whole(st, ask) } else { apply_each(st, ask) }', s)
        # Risky settings of any other request: on record and with the timer running before the first of them is written.
        block = body(s, 'fn try_rows(')
        order = ['snapshot_replace(st, &plan, false)', 'trial::start(', 'write_rows(st, rows, false, Rule::Whole(&saved)', 'rollback_replace(st, before, &saved']
        self.assertEqual(sorted(order, key=block.index), order)
        self.assertIn('if out.get("rolled_back").is_some() { return out; }', s)

    def test_cen09_firmware_batch_must_pass_entire_preflight(self):
        s = source(FW)
        block = s[s.index('Value::Array(items) => {'):s.index('Value::Object(o) => write_one')]
        self.assertLess(block.index('checked.iter().any(Result::is_err)'), block.index('write_verified(&targets)'))
        self.assertIn('let rollbacks = write_verified(&undo_refs)', block)

    def test_cen10_v3_requires_independent_reference_points(self):
        s = source(NV)
        block = body(s, 'fn v3_agrees(')
        self.assertIn('independent.len() >= 2', block)
        self.assertIn('anchors.iter().all(', block)

    def test_cen11_reload_error_is_separate_status(self):
        s = source(NET)
        self.assertIn('enum ReloadState { Applied, Failed, Pending }', s)
        reply = body(s, 'fn reload_state(')
        self.assertRegex(reply, r'if a\["revision"\] != revision\s*\{\s*ReloadState::Pending')
        self.assertRegex(reply, r'if a\["error"\].is_string\(\)\s*\{\s*ReloadState::Failed')
        self.assertIn('v["reload_state"] = json!(', s)


if __name__ == '__main__':
    unittest.main()
