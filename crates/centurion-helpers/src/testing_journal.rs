//! What Health → Advanced → Testing changed, kept by root so that the way back survives the window.
//!
//! /var/lib/centurion/testing-changes.json (root-owned, world-readable):
//!   {"boot", "changes": [{"kind", "id", "identity", "label", "original", "applied", "boot"?}], "trial"?: {"id", "deadline_ms", "ms", "before"}}
//!
//! * `original` is the value before the first Testing change, however many follow. A change back to it drops the entry.
//! * The file is on disk before the hardware is written: after a hang it names what was being tried.
//! * A reboot resets every setting, so no entry outlives its boot. `boot` marks what the boot preset wrote (testing_presets).
//! * `trial` always belongs to the last change: nothing else is written while one runs.
//!
//! The hardware is reached only through `Hardware`, so the rules here are tested without any.

use serde::{Deserialize, Serialize};
use serde_json::{json, Value};
use std::io;

const FILE: &str = "/var/lib/centurion/testing-changes.json";
/// Held by everything that writes a Testing setting or the journal.
pub(crate) const LOCK: &str = "testing-knobs";
pub const TRIAL_MS: i64 = 15_000;

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct Change {
    pub kind: String,
    pub id: String,
    pub identity: String,
    pub label: String,
    pub original: Value,
    pub applied: Value,
    #[serde(default, skip_serializing_if = "std::ops::Not::not")]
    pub boot: bool,
}

impl Change {
    pub fn same_target(&self, other: &Change) -> bool {
        self.kind == other.kind && self.id == other.id && self.identity == other.identity
    }
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct Trial { pub id: String, pub deadline_ms: i64, ms: i64, before: Value }

#[derive(Clone, Debug, Default, PartialEq, Serialize, Deserialize)]
pub struct Journal {
    boot: String,
    pub changes: Vec<Change>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub trial: Option<Trial>,
}

pub trait Hardware {
    /// The running value, in the form `Change::applied` has; None when the target is gone.
    fn live(&self, change: &Change) -> Option<Value>;
    fn write(&self, change: &Change, from: &Value, to: &Value) -> Result<(), String>;
}

/// Includes time spent suspended, like the GUI's countdown.
pub fn boot_ms() -> i64 {
    let mut time = libc::timespec { tv_sec: 0, tv_nsec: 0 };
    unsafe { libc::clock_gettime(libc::CLOCK_BOOTTIME, &mut time) };
    time.tv_sec * 1000 + time.tv_nsec / 1_000_000
}

impl Journal {
    pub fn load() -> Journal {
        let saved = crate::read_root_file(FILE, 256 * 1024).and_then(|s| serde_json::from_str(&s).ok()).unwrap_or_default();
        Self::for_boot(saved, crate::bootguard::boot_id())
    }

    fn for_boot(mut saved: Journal, boot: String) -> Journal {
        if saved.boot != boot { return Journal { boot, ..Default::default() }; }
        // Older versions listed saved driver options here. They are edited in NVIDIA → Driver options now.
        saved.changes.retain(|c| c.kind != "nvidia");
        saved
    }

    pub fn save(&self) -> Result<(), String> {
        crate::secure_dir(crate::defaults::DIR)?;
        crate::write_root_file(FILE, &serde_json::to_vec(self).map_err(|e| e.to_string())?)?;
        crate::stability::record_now();
        Ok(())
    }

    /// An experiment is on the hardware now. What the boot preset wrote is the machine's normal state.
    pub fn in_effect(&self) -> bool { self.changes.iter().any(|c| !c.boot) }

    pub fn find(&self, target: &Change) -> Option<&Change> { self.changes.iter().find(|c| c.same_target(target)) }

    /// Notes a change about to be written; `change.original` is the running value, `trial` an ID and a duration in ms.
    pub fn begin(&mut self, mut change: Change, trial: Option<(String, i64)>) {
        self.trial = trial.map(|(id, ms)| Trial { id, deadline_ms: boot_ms() + ms, ms, before: change.original.clone() });
        if let Some(i) = self.changes.iter().position(|c| c.same_target(&change)) {
            let earlier = self.changes.remove(i);
            // Set by something else since: that value is what Testing replaces now.
            if earlier.applied == change.original { change.original = earlier.original; }
        }
        self.changes.push(change);
    }

    /// After the write, successful or not: keeps what the hardware reports. Unreadable counts as written.
    pub fn settle(&mut self, live: Option<Value>) {
        if let Some(trial) = &mut self.trial { trial.deadline_ms = boot_ms() + trial.ms; }
        let Some(live) = live else { return };
        if self.trial.as_ref().is_some_and(|t| t.before == live) { self.trial = None; }
        self.set_last(live);
    }

    fn set_last(&mut self, value: Value) {
        let Some(last) = self.changes.last_mut() else { return };
        if last.original == value {
            self.changes.pop();
            self.trial = None; // it belonged to that change
        } else { last.applied = value; }
    }

    /// Ends the trial with the value it replaced. On failure the change stays listed, so it can still be restored.
    pub fn revert_trial(&mut self, hw: &dyn Hardware) -> Result<(), String> {
        let (Some(trial), Some(change)) = (self.trial.take(), self.changes.last()) else { return Ok(()) };
        put_back(hw, change, &trial.before)?;
        self.set_last(trial.before);
        Ok(())
    }

    /// Before a new write: ends a trial whose time is over. Err: one is still running, or its rollback failed.
    /// Ok(true): there was one, and its previous value is back.
    pub fn finish_trial(&mut self, hw: &dyn Hardware, save: &dyn Fn(&Journal) -> Result<(), String>) -> Result<bool, String> {
        let Some(trial) = &self.trial else { return Ok(false) };
        if trial.deadline_ms > boot_ms() { return Err("Keep or revert the previous change first".into()); }
        let result = self.revert_trial(hw);
        save(self)?;
        result.map(|()| true)
    }

    /// Restores the originals, newest change first: all of them, or only `target`. A value that something else has set
    /// since is reported once and is then no longer Testing's. One row per setting, whatever became of the others:
    /// {"kind", "label", "original", "applied", "live": the value now, null when unreadable, "error"?}.
    pub fn restore(&mut self, hw: &dyn Hardware, target: Option<&Change>) -> Vec<Value> {
        let mut rows = Vec::new();
        for i in (0..self.changes.len()).rev() {
            let change = &mut self.changes[i];
            if target.is_some_and(|t| !t.same_target(change)) { continue; }
            let foreign = hw.live(change).is_some_and(|v| v != change.original && v != change.applied);
            let result = put_back(hw, change, &change.original);
            let done = foreign || result.is_ok();
            let live = hw.live(change);
            let mut row = json!({"kind": change.kind, "label": change.label, "original": change.original,
                "applied": change.applied, "live": live});
            if let Err(e) = result { row["error"] = json!(e); }
            rows.push(row);
            if done {
                if i + 1 == self.changes.len() { self.trial = None; }
                self.changes.remove(i);
            } else if let Some(live) = live { change.applied = live; }
        }
        rows
    }
}

/// The errors in the rows of `Journal::restore`, one line each; None = every setting is back.
pub fn restore_error(rows: &[Value]) -> Option<String> {
    let errors: Vec<_> = rows.iter().filter_map(|r| Some(format!("{}: {}", r["label"].as_str()?, r["error"].as_str()?))).collect();
    (!errors.is_empty()).then(|| errors.join("\n"))
}

/// Never overwrites a value that something else has set since.
fn put_back(hw: &dyn Hardware, change: &Change, to: &Value) -> Result<(), String> {
    let live = hw.live(change).ok_or("The setting is no longer available")?;
    if live == *to { return Ok(()); }
    if live != change.applied { return Err("Changed outside Testing. The value was left as it is".into()); }
    hw.write(change, &live, to)?;
    if hw.live(change).as_ref() != Some(to) { return Err("The original value was not confirmed".into()); }
    Ok(())
}

/// Starts this binary again as the trial's timer, detached: it reverts even if the window or the desktop is gone.
pub fn spawn_worker(id: &str) -> Result<(), String> {
    use std::os::unix::process::CommandExt;
    use std::process::{Command, Stdio};
    let mut worker = Command::new("/proc/self/exe");
    worker.args([WORKER_ARG, id]).env_clear().current_dir("/")
        .stdin(Stdio::null()).stdout(Stdio::null()).stderr(Stdio::null());
    unsafe {
        worker.pre_exec(|| if libc::setsid() < 0 { Err(io::Error::last_os_error()) } else { Ok(()) });
    }
    worker.spawn().map(drop).map_err(|e| format!("Could not start the rollback timer: {e}"))
}

pub const WORKER_ARG: &str = "--testing-trial-worker";

pub fn worker(id: &str, hw: &dyn Hardware) -> Result<(), String> {
    if unsafe { libc::geteuid() } != 0 || std::env::var_os("PKEXEC_UID").is_some() { return Err("Internal operation".into()); }
    let mut tries = 0;
    loop {
        // Waits here while the write itself is still running.
        let Ok(lock) = crate::helper_lock(LOCK) else {
            tries += 1;
            if tries > 5 { return Err("The rollback timer could not take the Testing lock".into()); }
            std::thread::sleep(std::time::Duration::from_millis(500));
            continue;
        };
        let mut journal = Journal::load();
        let Some(trial) = journal.trial.as_ref().filter(|t| t.id == id) else { return Ok(()) };
        let left = trial.deadline_ms - boot_ms();
        if left <= 0 {
            crate::watchdog(60);
            let result = journal.revert_trial(hw);
            crate::wlog::log("Testing trial", &format!("not kept: {}", result.as_ref().err().map_or("previous value restored", |e| e)));
            return journal.save();
        }
        drop(lock);
        std::thread::sleep(std::time::Duration::from_millis(left.min(500) as u64));
    }
}

pub fn trial_json(trial: &Trial) -> Value { json!({"id": trial.id, "deadline_ms": trial.deadline_ms}) }

#[cfg(test)]
mod tests {
    use super::*;
    use std::cell::RefCell;
    use std::collections::BTreeMap;

    #[derive(Default)]
    struct Fake { values: RefCell<BTreeMap<String, Value>>, writes: RefCell<Vec<String>>, stuck: bool }
    impl Hardware for Fake {
        fn live(&self, c: &Change) -> Option<Value> { self.values.borrow().get(&c.id).cloned() }
        fn write(&self, c: &Change, _: &Value, to: &Value) -> Result<(), String> {
            self.writes.borrow_mut().push(c.id.clone());
            if !self.stuck { self.values.borrow_mut().insert(c.id.clone(), to.clone()); }
            Ok(())
        }
    }
    impl Fake {
        fn with(items: &[(&str, i64)]) -> Fake {
            let fake = Fake::default();
            for (k, v) in items { fake.set(k, *v); }
            fake
        }
        fn set(&self, id: &str, v: i64) { self.values.borrow_mut().insert(id.into(), json!([v])); }
        fn get(&self, id: &str) -> Value { self.values.borrow()[id].clone() }
        /// One Testing write, as testing_knobs does it.
        fn change(&self, j: &mut Journal, id: &str, v: i64, trial: bool) {
            j.begin(change(id, self.get(id), json!([v])), trial.then(|| ("t".into(), TRIAL_MS)));
            self.set(id, v);
            j.settle(Some(self.get(id)));
        }
    }
    fn change(id: &str, original: Value, applied: Value) -> Change {
        Change { kind: "pcie".into(), id: id.into(), identity: "i".into(), label: id.into(), original, applied, boot: false }
    }

    #[test]
    fn a_chain_of_changes_returns_to_the_first_value() {
        let (hw, mut j) = (Fake::with(&[("a", 4)]), Journal::default());
        for v in [3, 2, 1] { hw.change(&mut j, "a", v, false); }
        assert_eq!((j.changes.len(), &j.changes[0].original, &j.changes[0].applied), (1, &json!([4]), &json!([1])));
        assert_eq!(j.restore(&hw, None), [json!({"kind": "pcie", "label": "a", "original": [4], "applied": [1], "live": [4]})]);
        assert_eq!(hw.get("a"), json!([4]));
        assert!(j.changes.is_empty());
    }

    #[test]
    fn changing_back_by_hand_drops_the_entry() {
        let (hw, mut j) = (Fake::with(&[("a", 4), ("b", 4)]), Journal::default());
        hw.change(&mut j, "b", 3, false);
        hw.change(&mut j, "a", 3, false);
        hw.change(&mut j, "a", 4, true);
        assert_eq!((j.changes.len(), j.changes[0].id.as_str()), (1, "b"));
        // The original needs no trial: its end would act on the entry now last.
        assert!(j.trial.is_none());
    }

    #[test]
    fn a_trial_goes_back_one_step_and_keeps_the_original() {
        let (hw, mut j) = (Fake::with(&[("a", 4)]), Journal::default());
        hw.change(&mut j, "a", 3, false);
        hw.change(&mut j, "a", 1, true);
        j.revert_trial(&hw).unwrap();
        assert_eq!((hw.get("a"), j.trial.is_none()), (json!([3]), true));
        assert_eq!((&j.changes[0].original, &j.changes[0].applied), (&json!([4]), &json!([3])));
        // First change of a setting: the trial's end leaves nothing behind.
        let mut j = Journal::default();
        hw.change(&mut j, "a", 2, true);
        j.revert_trial(&hw).unwrap();
        assert!(j.changes.is_empty());
    }

    #[test]
    fn a_new_write_ends_an_expired_trial_and_waits_for_a_running_one() {
        let saved = RefCell::new(Vec::new());
        let save = |j: &Journal| { saved.borrow_mut().push(j.trial.is_some()); Ok(()) };
        let (hw, mut j) = (Fake::with(&[("a", 4)]), Journal::default());
        assert_eq!(j.finish_trial(&hw, &save), Ok(false));
        hw.change(&mut j, "a", 1, true);
        assert_eq!(j.finish_trial(&hw, &save).unwrap_err(), "Keep or revert the previous change first");
        assert!(j.trial.is_some() && saved.borrow().is_empty() && hw.get("a") == json!([1]));
        j.trial.as_mut().unwrap().deadline_ms = boot_ms();
        assert_eq!(j.finish_trial(&hw, &save), Ok(true));
        assert_eq!((hw.get("a"), &*saved.borrow()), (json!([4]), &vec![false]));
        // The rollback failed: the trial is over all the same, and that is on disk.
        let (hw, mut j) = (Fake { stuck: true, ..Fake::with(&[("a", 4)]) }, Journal::default());
        hw.change(&mut j, "a", 1, true);
        j.trial.as_mut().unwrap().deadline_ms = boot_ms();
        hw.set("a", 1);
        assert!(j.finish_trial(&hw, &save).is_err());
        assert_eq!((j.trial.is_none(), saved.borrow().len()), (true, 2));
        assert_eq!(j.finish_trial(&hw, &|_| Err("disk".into())), Ok(false));
    }

    #[test]
    fn a_write_that_changed_nothing_leaves_no_trial() {
        let mut j = Journal::default();
        j.begin(change("a", json!([4]), json!([1])), Some(("t".into(), TRIAL_MS)));
        j.settle(Some(json!([4])));
        assert_eq!((j.trial, j.changes.len()), (None, 0));
        // Unreadable afterwards: assume it was written, the trial stays armed.
        let mut j = Journal::default();
        j.begin(change("a", json!([4]), json!([1])), Some(("t".into(), TRIAL_MS)));
        j.settle(None);
        assert!(j.trial.is_some() && j.changes[0].applied == json!([1]));
    }

    #[test]
    fn foreign_missing_and_unconfirmed_values_are_reported() {
        let (hw, mut j) = (Fake::with(&[("a", 4), ("b", 4), ("c", 4)]), Journal::default());
        for id in ["a", "b", "c"] { hw.change(&mut j, id, 1, false); }
        hw.set("a", 2);
        hw.values.borrow_mut().remove("b");
        let rows = j.restore(&hw, None);
        let error = restore_error(&rows).unwrap();
        assert!(error.contains("a: Changed outside") && error.contains("b: The setting is no longer"), "{error}");
        assert_eq!(*hw.writes.borrow(), ["c"]);
        // Newest first: c is back, b is gone, a keeps the foreign value, which only this reply still knows.
        assert_eq!(rows.iter().map(|r| r["live"].clone()).collect::<Vec<_>>(), [json!([4]), Value::Null, json!([2])]);
        assert!(rows[0].get("error").is_none());
        assert_eq!(j.changes.iter().map(|c| c.id.as_str()).collect::<Vec<_>>(), ["b"], "a foreign value is reported once");
        // Changed elsewhere to 2, then again in Testing: 2 is the value to return to.
        let (hw, mut j) = (Fake::with(&[("a", 4)]), Journal::default());
        hw.change(&mut j, "a", 1, false);
        hw.set("a", 2);
        hw.change(&mut j, "a", 3, false);
        assert_eq!(j.changes[0].original, json!([2]));

        let (hw, mut j) = (Fake { stuck: true, ..Fake::with(&[("a", 4)]) }, Journal::default());
        hw.change(&mut j, "a", 1, true);
        assert!(j.revert_trial(&hw).is_err());
        assert!(j.trial.is_none() && j.changes.len() == 1, "a failed rollback ends the trial and stays restorable");
    }

    #[test]
    fn restoring_one_setting_leaves_the_others_and_their_trial() {
        let (hw, mut j) = (Fake::with(&[("a", 4), ("b", 4)]), Journal::default());
        hw.change(&mut j, "a", 1, false);
        hw.change(&mut j, "b", 1, true);
        let a = j.changes[0].clone();
        assert_eq!(restore_error(&j.restore(&hw, Some(&a))), None);
        assert_eq!((hw.get("a"), hw.get("b"), j.trial.is_some()), (json!([4]), json!([1]), true));
        // Restore all: newest first, and the trial is over.
        hw.change(&mut j, "a", 1, false);
        hw.writes.borrow_mut().clear();
        assert_eq!(restore_error(&j.restore(&hw, None)), None);
        assert_eq!(*hw.writes.borrow(), ["a", "b"]);
        assert!(j.trial.is_none());
    }

    #[test]
    fn a_reboot_empties_the_journal() {
        let mut j = Journal { boot: "old".into(), ..Default::default() };
        j.begin(change("a", json!([4]), json!([1])), Some(("t".into(), TRIAL_MS)));
        assert!(j.in_effect());
        assert_eq!(Journal::for_boot(j.clone(), "old".into()), j);
        assert_eq!(Journal::for_boot(j, "new".into()), Journal { boot: "new".into(), ..Default::default() });
        // An entry of an older version: a driver option, no longer handled here.
        let old = Change { kind: "nvidia".into(), ..change("n", json!([""]), json!(["1"])) };
        let j = Journal { boot: "b".into(), changes: vec![old], trial: None };
        assert!(Journal::for_boot(j, "b".into()).changes.is_empty());
    }
}
