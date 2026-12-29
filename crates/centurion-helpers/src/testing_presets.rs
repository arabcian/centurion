//! Named sets of the settings kept in Health → Advanced → Misc, and the one that is loaded at boot.
//!
//! /etc/centurion/testing-presets.json (root-owned, world-readable):
//!   {"boot": name | null, "presets": [{"name", "settings": [{"kind", "id", "label", "device", "value"}]}]}
//! /var/lib/centurion/testing-preset-boot.json: what became of the boot preset, {"boot_id", "name", "error"?, "results"}
//!
//! * A preset is a copy of the journal's kept changes: no request carries a value to save or to write.
//! * PCI addresses, NVMe numbers and inodes change between boots. `device` names the hardware itself, and a setting is
//!   written only to that hardware, under its new address if it moved.
//! * What a preset writes is recorded in the journal like any other change, so "restore" undoes it.

use crate::testing_journal::{self as journal, Change, Hardware, Journal};
use crate::testing_knobs::{self as knobs, LOCK};
use serde::{Deserialize, Serialize};
use serde_json::{json, Value};
use std::time::{Duration, Instant};

const FILE: &str = "/etc/centurion/testing-presets.json";
const BOOT_RESULT: &str = "/var/lib/centurion/testing-preset-boot.json";
const SERVICE: &str = "centurion-tune";
const MAX_PRESETS: usize = 20;
/// Drivers may still be binding their devices when the boot service starts.
const BOOT_WAIT: Duration = Duration::from_secs(10);

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
struct Setting { kind: String, id: String, label: String, device: String, value: Value }

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
struct Preset { name: String, settings: Vec<Setting> }

#[derive(Clone, Debug, Default, PartialEq, Serialize, Deserialize)]
struct Store { boot: Option<String>, presets: Vec<Preset> }

/// A setting this machine has now: its journal target, its label and the hardware behind it.
pub(crate) struct Candidate { pub target: Change, pub device: String }

impl Store {
    /// A damaged file is an error, so that saving never replaces presets it could not read.
    fn load() -> Result<Store, String> {
        if !std::path::Path::new(FILE).exists() { return Ok(Store::default()); }
        crate::read_root_file(FILE, 1024 * 1024).and_then(|s| serde_json::from_str(&s).ok())
            .ok_or_else(|| format!("{FILE} cannot be read"))
    }

    fn save(&self) -> Result<(), String> {
        crate::secure_dir("/etc/centurion")?;
        crate::write_root_file(FILE, &serde_json::to_vec_pretty(self).map_err(|e| e.to_string())?)
    }

    fn put(&mut self, preset: Preset) -> Result<(), String> {
        if let Some(old) = self.presets.iter_mut().find(|p| p.name == preset.name) { *old = preset; return Ok(()); }
        if self.presets.len() >= MAX_PRESETS { return Err(format!("There are already {MAX_PRESETS} presets. Delete one first")); }
        self.presets.push(preset);
        Ok(())
    }

    /// The boot preset was chosen with the administrator password, saving needs only the PIN: its content stays.
    fn check_replace(&self, name: &str, settings: &[Setting]) -> Result<(), String> {
        if self.boot.as_deref() == Some(name) && !self.find(name).is_ok_and(|p| p.settings == settings) {
            return Err("This preset is loaded at boot. Turn its boot loading off first, or save under another name".into());
        }
        Ok(())
    }

    fn remove(&mut self, name: &str) {
        self.presets.retain(|p| p.name != name);
        if self.boot.as_deref() == Some(name) { self.boot = None; }
    }

    fn find(&self, name: &str) -> Result<&Preset, String> {
        self.presets.iter().find(|p| p.name == name).ok_or_else(|| "There is no preset with this name".into())
    }
}

fn valid_name(name: &str) -> bool {
    !name.is_empty() && name.len() <= 64 && name.trim() == name && name.chars().all(|c| c.is_alphanumeric() || " _-.".contains(c))
}

/// The part of an ID that names the setting: "0000:02:00.0/l1_aspm" → "l1_aspm". Empty when the ID is only a device.
fn setting_key(id: &str) -> &str { id.split_once('/').map_or("", |(_, key)| key) }

/// The same setting on the same hardware: at its old address, or at the only other address it is found under.
fn resolve<'a>(setting: &Setting, now: &'a [Candidate]) -> Result<&'a Candidate, String> {
    let same = |c: &&Candidate| c.target.kind == setting.kind && c.device == setting.device
        && (c.target.id == setting.id || (!setting.device.is_empty() && setting_key(&c.target.id) == setting_key(&setting.id)));
    let found: Vec<_> = now.iter().filter(same).collect();
    match found.iter().find(|c| c.target.id == setting.id).or(if found.len() == 1 { found.first() } else { None }) {
        Some(candidate) => Ok(candidate),
        None if found.is_empty() => Err("This hardware or setting is not available now".into()),
        None => Err("Several identical devices match, and none has the saved address".into()),
    }
}

/// The changes in effect, as a preset. The second list names those that something else has changed since.
fn capture(journal: &Journal, hw: &dyn Hardware, now: &[Candidate]) -> (Vec<Setting>, Vec<String>) {
    let (mut settings, mut skipped) = (Vec::new(), Vec::new());
    for change in &journal.changes {
        match now.iter().find(|c| c.target.same_target(change)) {
            Some(c) if hw.live(change).as_ref() == Some(&change.applied) => settings.push(Setting {
                kind: change.kind.clone(), id: change.id.clone(), label: change.label.clone(),
                device: c.device.clone(), value: change.applied.clone() }),
            _ => skipped.push(change.label.clone()),
        }
    }
    (settings, skipped)
}

/// Writes every setting that differs. One that fails does not stop the others.
fn write_all(settings: &[Setting], journal: &mut Journal, hw: &dyn Hardware, now: &[Candidate], boot: bool,
             save: &dyn Fn(&Journal) -> Result<(), String>) -> Vec<Value> {
    settings.iter().map(|setting| {
        let mut run = || -> Result<Value, String> {
            let candidate = resolve(setting, now)?;
            let live = hw.live(&candidate.target).ok_or("The running value could not be read")?;
            if live == setting.value { return Ok(live); }
            let change = Change { original: live.clone(), applied: setting.value.clone(), boot, ..candidate.target.clone() };
            journal.begin(change.clone(), None);
            save(journal)?; // on disk before the hardware is touched
            let result = hw.write(&change, &live, &setting.value);
            let after = hw.live(&change);
            journal.settle(after.clone());
            save(journal)?;
            result?;
            match after {
                Some(value) if value == setting.value => Ok(value),
                _ => Err("The new value was not confirmed".into()),
            }
        };
        let mut row = json!({"kind": setting.kind, "id": setting.id, "label": setting.label, "value": setting.value});
        if let Err(e) = run() { row["error"] = json!(e); }
        row
    }).collect()
}

fn reply(results: Vec<Value>) -> Value {
    let mut out = journal::restore_error(&results).map_or_else(|| json!({"ok": true}), |e| json!({"ok": false, "error": e}));
    out["results"] = json!(results);
    out
}

/// systemd: enable. OpenRC: the service is usually in the "boot" runlevel, where it must not be added a second time.
fn enable_service() -> bool {
    std::path::Path::new("/etc/runlevels/boot").join(SERVICE).exists() || crate::tune::service_boot(SERVICE, true)
}

/// The Testing lock and a journal without a running trial.
fn open() -> Result<(impl Sized, Journal), String> {
    let lock = crate::helper_lock(LOCK)?;
    let mut journal = Journal::load();
    if let Some(trial) = &journal.trial {
        if trial.deadline_ms > journal::boot_ms() { return Err("Keep or revert the previous change first".into()); }
        let result = journal.revert_trial(&knobs::Sysfs);
        journal.save()?;
        result?;
    }
    Ok((lock, journal))
}

/// tune-helper:
///   testing_preset_save    {"name"}         the changes in effect now
///   testing_preset_apply   {"name"}         the reply's "results" has a row per setting, "error" in those that failed
///   testing_preset_delete  {"name"}
///   testing_preset_boot    {"name" | null}  tune-admin-helper: administrator password
pub fn control(req: &Value) -> Value {
    if let Some(reply) = crate::refuse_during_calibration() { return reply; }
    crate::watchdog(170);
    let run = || -> Result<Value, String> {
        let name = req["name"].as_str().unwrap_or("");
        let (_lock, mut journal) = open()?;
        let mut store = Store::load()?;
        match req["op"].as_str().unwrap_or("") {
            "testing_preset_save" => {
                if !valid_name(name) { return Err("Use letters, digits, spaces, dots, hyphens and underscores for the name, at most 64 bytes".into()); }
                let (settings, skipped) = capture(&journal, &knobs::Sysfs, &knobs::candidates());
                if settings.is_empty() { return Err("No changed setting is in effect, so there is nothing to save".into()); }
                let saved = settings.len();
                store.check_replace(name, &settings)?;
                store.put(Preset { name: name.into(), settings })?;
                store.save()?;
                Ok(json!({"ok": true, "saved": saved, "skipped": skipped}))
            }
            "testing_preset_delete" => {
                store.remove(name);
                store.save()?;
                Ok(json!({"ok": true}))
            }
            "testing_preset_boot" => {
                if req["name"].is_null() { store.boot = None; } else { store.boot = Some(store.find(name)?.name.clone()); }
                store.save()?;
                Ok(json!({"ok": true, "service": store.boot.is_none() || enable_service()}))
            }
            "testing_preset_apply" => {
                let preset = store.find(name)?;
                Ok(reply(write_all(&preset.settings, &mut journal, &knobs::PresetWrites, &knobs::candidates(), false, &Journal::save)))
            }
            _ => Err("unknown op".into()),
        }
    };
    run().unwrap_or_else(|e| json!({"ok": false, "error": e}))
}

/// `tune-helper boot`, after the Optimizations preset. The service does not start it while the boot guard has the presets
/// paused. None = no boot preset, or a calibration measures this boot first and runs the boot op again when it is done.
pub fn apply_boot() -> Option<Value> {
    if crate::calctx::boot_calibration_pending() { return None; }
    let store = match Store::load() { Ok(s) => s, Err(e) => return Some(json!({"ok": false, "error": e})) };
    let preset = store.boot.as_deref().and_then(|name| store.find(name).ok())?;
    let run = || -> Result<Value, String> {
        let (_lock, mut journal) = open()?;
        let started = Instant::now();
        let mut now = knobs::candidates();
        while started.elapsed() < BOOT_WAIT && preset.settings.iter().any(|s| resolve(s, &now).is_err()) {
            std::thread::sleep(Duration::from_millis(500));
            now = knobs::candidates();
        }
        Ok(reply(write_all(&preset.settings, &mut journal, &knobs::PresetWrites, &now, true, &Journal::save)))
    };
    let mut out = run().unwrap_or_else(|e| json!({"ok": false, "error": e}));
    out["name"] = json!(preset.name);
    out["boot_id"] = json!(crate::bootguard::boot_id());
    if let Err(e) = crate::write_root_file(BOOT_RESULT, out.to_string().as_bytes()) { crate::wlog::log("Misc preset", &e); }
    Some(out)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::cell::RefCell;
    use std::collections::BTreeMap;

    #[derive(Default)]
    struct Fake { values: RefCell<BTreeMap<String, Value>>, writes: RefCell<Vec<String>>, refuse: &'static str }
    impl Hardware for Fake {
        fn live(&self, c: &Change) -> Option<Value> { self.values.borrow().get(&c.id).cloned() }
        fn write(&self, c: &Change, _: &Value, to: &Value) -> Result<(), String> {
            self.writes.borrow_mut().push(c.id.clone());
            if c.id == self.refuse { return Err("refused".into()); }
            self.values.borrow_mut().insert(c.id.clone(), to.clone());
            Ok(())
        }
    }
    fn fake(items: &[(&str, &str)]) -> Fake {
        Fake { values: RefCell::new(items.iter().map(|(k, v)| ((*k).to_owned(), json!([v]))).collect()), ..Default::default() }
    }
    fn candidate(id: &str, device: &str) -> Candidate {
        Candidate { device: device.into(), target: Change { kind: "pcie-aspm".into(), id: id.into(), identity: format!("now-{id}"),
            label: id.into(), original: Value::Null, applied: Value::Null, boot: false } }
    }
    fn setting(id: &str, device: &str, value: &str) -> Setting {
        Setting { kind: "pcie-aspm".into(), id: id.into(), label: id.into(), device: device.into(), value: json!([value]) }
    }
    const SAVED: &dyn Fn(&Journal) -> Result<(), String> = &|_| Ok(());

    #[test]
    fn the_boot_preset_cannot_be_replaced_with_other_values() {
        let one = |value: i64| vec![Setting { kind: "k".into(), id: "i".into(), label: "l".into(), device: "d".into(), value: json!(value) }];
        let mut store = Store { boot: Some("P".into()), presets: vec![Preset { name: "P".into(), settings: one(0) }] };
        assert!(store.check_replace("P", &one(1)).is_err());
        assert!(store.check_replace("P", &one(0)).is_ok() && store.check_replace("Q", &one(1)).is_ok());
        store.boot = None;
        assert!(store.check_replace("P", &one(1)).is_ok());
    }

    #[test]
    fn a_setting_follows_its_hardware_and_never_lands_on_another() {
        let now = [candidate("2/l0s", "ssd-a"), candidate("3/l0s", "ssd-b"), candidate("3/clkpm", "ssd-b")];
        let id = |s: Setting| resolve(&s, &now).map(|c| c.target.id.clone());
        assert_eq!(id(setting("3/l0s", "ssd-b", "1")).unwrap(), "3/l0s");
        assert_eq!(id(setting("2/l0s", "ssd-b", "1")).unwrap(), "3/l0s", "the drives swapped places");
        assert!(id(setting("2/l0s", "gpu", "1")).unwrap_err().contains("not available"));
        // Two identical drives: only the saved address can tell them apart.
        let twins = [candidate("2/l0s", "ssd"), candidate("3/l0s", "ssd")];
        assert_eq!(resolve(&setting("3/l0s", "ssd", "1"), &twins).unwrap().target.id, "3/l0s");
        assert!(resolve(&setting("4/l0s", "ssd", "1"), &twins).is_err_and(|e| e.contains("Several")));
    }

    #[test]
    fn a_setting_without_hardware_behind_it_matches_by_id_only() {
        let now = [candidate("pb_actions_ms", "")];
        assert!(resolve(&setting("pb_actions_ms", "", "1"), &now).is_ok());
        assert!(resolve(&setting("metrics_table_loop_ms", "", "1"), &now).is_err());
    }

    #[test]
    fn a_preset_survives_a_reboot_and_can_be_restored() {
        let now = [candidate("2/l0s", "a"), candidate("3/l0s", "b"), candidate("4/l0s", "c")];
        let hw = fake(&[("2/l0s", "0"), ("3/l0s", "0"), ("4/l0s", "0")]);
        let mut journal = Journal::default();
        for (c, v) in now.iter().zip(["1", "1", "1"]) {
            journal.begin(Change { original: json!(["0"]), applied: json!([v]), ..c.target.clone() }, None);
            hw.write(&c.target, &Value::Null, &json!([v])).unwrap();
        }
        hw.values.borrow_mut().insert("4/l0s".into(), json!(["0"])); // changed elsewhere since
        let (settings, skipped) = capture(&journal, &hw, &now);
        assert_eq!((settings.len(), skipped), (2, vec!["4/l0s".to_owned()]));

        let hw = Fake { refuse: "2/l0s", ..fake(&[("2/l0s", "0"), ("3/l0s", "0")]) };
        let mut journal = Journal::default();
        let rows = write_all(&settings, &mut journal, &hw, &now, true, SAVED);
        assert_eq!(rows[0]["error"], "refused");
        assert!(rows[1].get("error").is_none(), "one failure does not stop the rest");
        assert_eq!(journal.changes.len(), 1);
        assert!(!journal.in_effect(), "a boot preset is the machine's normal state, not an experiment");
        // Again: nothing left to write for the one that is set.
        hw.writes.borrow_mut().clear();
        write_all(&settings[1..], &mut journal, &hw, &now, true, SAVED);
        assert!(hw.writes.borrow().is_empty());
        assert_eq!(journal::restore_error(&journal.restore(&hw, None)), None);
        assert_eq!(hw.values.borrow()["3/l0s"], json!(["0"]));
    }

    #[test]
    fn nothing_is_written_when_the_journal_cannot_be_saved() {
        let hw = fake(&[("2/l0s", "0")]);
        let rows = write_all(&[setting("2/l0s", "a", "1")], &mut Journal::default(), &hw, &[candidate("2/l0s", "a")], true, &|_| Err("disk full".into()));
        assert_eq!(rows[0]["error"], "disk full");
        assert!(hw.writes.borrow().is_empty());
    }

    #[test]
    fn the_store_replaces_by_name_and_forgets_a_deleted_boot_preset() {
        let preset = |name: &str, v: &str| Preset { name: name.into(), settings: vec![setting("2/l0s", "a", v)] };
        let mut store = Store::default();
        store.put(preset("Battery", "1")).unwrap();
        store.put(preset("Battery", "0")).unwrap();
        assert_eq!((store.presets.len(), &store.presets[0].settings[0].value), (1, &json!(["0"])));
        store.boot = Some("Battery".into());
        store.remove("Battery");
        assert_eq!(store, Store::default());
        for i in 0..MAX_PRESETS { store.put(preset(&i.to_string(), "1")).unwrap(); }
        assert!(store.put(preset("one more", "1")).is_err());
        for bad in ["", " a", "a/b", "a\nb"] { assert!(!valid_name(bad), "{bad:?}"); }
        assert!(valid_name("Pil ömrü 1.0"));
    }
}
