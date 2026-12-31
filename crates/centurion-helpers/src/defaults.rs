//! Boot defaults and per-key outcome history: the anchor autotune adapts from.
//!
//! * defaults.json - every tunable's value early in boot: after the kernel,
//!   the distro and the user's own sysctl.conf, before TLP and before any Centurion
//!   preset. Captured by `centurion-boot-guard arm` (and by the centurion-tune boot op as
//!   a fallback). "clean" = no Centurion state existed and TLP had not run yet;
//!   "unclean" says which of the two it was. TLP can run before any service: its udev rule
//!   (85-tlp.rules, `change` events of a power supply, which every battery and charger driver
//!   sends when it registers) starts `tlp auto` while udev settles the boot, so ordering
//!   centurion-boot-guard before the tlp service does not by itself make a snapshot clean.
//!   TLP changes only the settings it knows (`tlp_manages`); the others are boot values still.
//!   A clean snapshot is never replaced by a dirty one of the same kernel.
//!   Radio switches (rf.*, tune::user_switch) are never part of it: their early-boot state is
//!   whatever rfkill had before systemd-rfkill / NetworkManager restored it, not a default.
//! * outcomes.json - per key: how often a changed value was applied and how
//!   often the pressure guard rolled it back (restore read back as the original).
//!   Autotune turns rollbacks into a stability cost; two rollbacks retire every
//!   non-default candidate of that key. Kept apart: how often the key was changed
//!   when a pressure verdict tripped (pressure_events: shared by every key of that
//!   apply, not proof of the cause) and how often its restore did not verify
//!   (failed_restores). Older files have neither; they are not reclassified.
//!
//! Both files are root-owned 0644 under /var/lib/centurion.

use crate::tune;
use serde_json::{json, Map, Value};
use std::collections::BTreeMap;
use std::path::Path;

pub const DIR: &str = "/var/lib/centurion";
pub const DEFAULTS_FILE: &str = "/var/lib/centurion/defaults.json";
pub const OUTCOMES_FILE: &str = "/var/lib/centurion/outcomes.json";
const TUNE_STATE: &str = "/run/centurion/tune/state.json";

#[derive(Clone, Debug, Default, PartialEq)]
pub struct Defaults {
    pub values: BTreeMap<String, String>, pub clean: bool, pub kernel: String,
    /// What had run before a snapshot that is not clean ("tlp", "centurion"); empty when not recorded.
    pub unclean: Vec<String>,
}

/// The settings TLP can change, by key prefix.
const TLP_KEYS: &[&str] = &["pm.", "usb.", "pci.aspm", "cpu.epp", "cpu.governor", "cpu.boost", "cpu.dynamic_epp", "cpu.min_freq",
                            "cpu.max_freq", "snd.", "net.wifi", "net.wol", "disk.", "gpu.amdgpu_abm", "gpu.amdgpu_dpm", "kernel.watchdog",
                            "vm.dirty_writeback", "vm.dirty_expire", "vm.laptop_mode", "blk.scheduler", "cpu.platform"];
pub fn tlp_manages(key: &str) -> bool { TLP_KEYS.iter().any(|p| key.starts_with(p)) }

impl Defaults {
    /// Whether the value on record for `key` is the machine's own: nothing that could have changed it had run.
    pub fn untouched(&self, key: &str) -> bool { self.clean || (self.unclean == ["tlp"] && !tlp_manages(key)) }
    /// What the value on record for `key` is, for a rationale.
    pub fn describe(&self, key: &str) -> &'static str {
        let ran = |who: &str| self.unclean.iter().any(|u| u == who);
        if self.clean { "Boot default (kernel + distro + your sysctl, before TLP/Centurion)." }
        else if self.untouched(key) { "Boot default (kernel + distro + your sysctl; TLP had already run, but does not manage this setting)." }
        else if ran("centurion") { "Value early in this boot, recorded after Centurion had changed settings: it may not be the boot default." }
        else if ran("tlp") { "Value early in this boot, recorded after TLP had run: it may be TLP's, not the boot default." }
        else { "Value early in this boot; the record is not clean (TLP or Centurion had already run), so it may not be the boot default." }
    }
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Outcome { pub applies: u32, pub rollbacks: u32, pub pressure_events: u32, pub failed_restores: u32 }

fn boot_id() -> String { crate::read_trimmed(Path::new("/proc/sys/kernel/random/boot_id")).unwrap_or_default() }
fn kernel() -> String { crate::read_trimmed(Path::new("/proc/sys/kernel/osrelease")).unwrap_or_default() }
fn now() -> u64 { std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_secs()).unwrap_or(0) }

fn read_json(path: &str) -> Option<Value> {
    crate::read_root_file(path, 512 * 1024).and_then(|s| serde_json::from_str(&s).ok())
}

/// Root: snapshot every single-valued tunable once per boot.
/// A live reading that is a value the knob accepts (see capture()).
pub fn storable(t: &tune::Tunable, v: &str) -> bool { tune::validate(t, &json!(v)).is_ok() }

pub fn capture() -> Result<Value, String> {
    let (id, kr) = (boot_id(), kernel());
    let old = read_json(DEFAULTS_FILE);
    if old.as_ref().is_some_and(|o| o["boot_id"] == json!(id)) {
        return Ok(json!({"captured": false, "reason": "already captured this boot"}));
    }
    let unclean: Vec<&str> = [("centurion", TUNE_STATE), ("tlp", "/run/tlp")].into_iter().filter(|(_, f)| Path::new(f).exists()).map(|(who, _)| who).collect();
    let clean = unclean.is_empty();
    if !clean && old.as_ref().is_some_and(|o| o["clean"] == json!(true) && o["kernel"] == json!(kr)) {
        return Ok(json!({"captured": false, "reason": "keeping the clean snapshot of this kernel"}));
    }
    let mut values = Map::new();
    let scx_active = crate::scx::active();
    let scx_known = crate::scx::baseline().is_some();
    for t in tune::TUNABLES {
        if !scx_known && matches!(t.key,"sched.ext"|"sched.ext_mode"){continue;}
        if scx_active && crate::scx::fair_key(t.key) { continue; }
        if tune::best_effort(t) || tune::user_switch(t) || tune::bound_storage(t) || !tune::vendor_ok(t) { continue; }
        // Only what can be written back: "mixed" (per-file values differ) and a byte-form dirty limit of 0
        // (the system runs the ratio form) are states, not values. Stored, they made every return to the
        // boot defaults report those knobs as failed.
        if let Some(v) = tune::boot_value(t).filter(|v| storable(t, v)) { values.insert(t.key.to_owned(), json!(v)); }
    }
    let body = json!({"boot_id": id, "kernel": kr, "time": now(), "clean": clean, "unclean": unclean, "values": values});
    crate::secure_dir(DIR)?;
    crate::write_root_file(DEFAULTS_FILE, &serde_json::to_vec_pretty(&body).unwrap())?;
    Ok(json!({"captured": true, "clean": clean, "unclean": unclean, "keys": body["values"].as_object().map_or(0, |m| m.len())}))
}

pub fn load() -> Option<Defaults> {
    parse_defaults(&read_json(DEFAULTS_FILE)?)
}

pub fn parse_defaults(v: &Value) -> Option<Defaults> {
    // Snapshots written before capture() skipped the radio switches can hold rf.wlan = 0 (captured
    // before the Wi-Fi was unblocked): ignored, so nothing anchors at or returns to "radio off".
    let values = v["values"].as_object()?.iter()
        .filter(|(k, _)| !tune::find(k).is_some_and(tune::user_switch))
        .filter_map(|(k, x)| Some((k.clone(), x.as_str()?.to_owned()))).collect();
    Some(Defaults { values, clean: v["clean"].as_bool().unwrap_or(false), kernel: v["kernel"].as_str().unwrap_or("").to_owned(),
        unclean: v["unclean"].as_array().into_iter().flatten().filter_map(|x| Some(x.as_str()?.to_owned())).collect() })
}

pub fn load_outcomes() -> BTreeMap<String, Outcome> {
    read_json(OUTCOMES_FILE).map(|v| parse_outcomes(&v)).unwrap_or_default()
}

pub fn parse_outcomes(v: &Value) -> BTreeMap<String, Outcome> {
    let n = |x: &Value, f: &str| x[f].as_u64().unwrap_or(0).min(u32::MAX as u64) as u32;
    v.as_object().into_iter().flatten().map(|(k, x)| (k.clone(), Outcome {
        applies: n(x, "applies"), rollbacks: n(x, "rollbacks"),
        pressure_events: n(x, "pressure_events"), failed_restores: n(x, "failed_restores"),
    })).collect()
}

/// Applies `change` to the outcomes as one locked read-modify-write.
fn update_outcomes(change: impl FnOnce(&mut BTreeMap<String, Outcome>)) {
    // An apply and the detached guard's rollback both record outside the tune lock: without this lock the
    // second read-modify-write could drop the first one's count. Best effort, as the record itself.
    let Ok(_lock) = crate::helper_lock("outcomes") else { return };
    let all = read_json(OUTCOMES_FILE).filter(Value::is_object);
    if all.is_none() { crate::set_aside(OUTCOMES_FILE); }
    let mut all = all.map(|v| parse_outcomes(&v)).unwrap_or_default();
    change(&mut all);
    let body: Map<String, Value> = all.iter().map(|(k, o)| (k.clone(), json!({"applies": o.applies, "rollbacks": o.rollbacks,
        "pressure_events": o.pressure_events, "failed_restores": o.failed_restores}))).collect();
    if crate::secure_dir(DIR).is_ok() {
        let _ = crate::write_root_file(OUTCOMES_FILE, &serde_json::to_vec_pretty(&Value::Object(body)).unwrap());
    }
}

/// One pressure verdict of the guard: every suspect (a key of that apply the guard still owned) gets a
/// pressure event; only a suspect whose restore read back as its original counts as a rollback; the
/// others keep a failed restore on record.
pub fn count_guard_event(all: &mut BTreeMap<String, Outcome>, suspects: &[String], verified: &[String]) {
    for k in suspects {
        let o = all.entry(k.clone()).or_default();
        o.pressure_events = o.pressure_events.saturating_add(1);
        if verified.contains(k) { o.rollbacks = o.rollbacks.saturating_add(1); } else { o.failed_restores = o.failed_restores.saturating_add(1); }
    }
}

/// Root: records one pressure verdict (see count_guard_event).
pub fn record_guard_event(suspects: &[String], verified: &[String]) {
    if suspects.is_empty() { return; }
    update_outcomes(|all| count_guard_event(all, suspects, verified));
}

/// Root: count applies (values that differ from the boot default) or rollbacks.
pub fn record(keys: &[String], rollback: bool) {
    if keys.is_empty() { return; }
    update_outcomes(|all| for k in keys {
        let o = all.entry(k.clone()).or_default();
        if rollback { o.rollbacks = o.rollbacks.saturating_add(1); } else { o.applies = o.applies.saturating_add(1); }
    });
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn radio_switches_are_not_defaults() {
        let d = parse_defaults(&json!({"clean": true, "kernel": "7.2",
            "values": {"vm.swappiness": "60", "rf.wlan": "0", "rf.bluetooth": "0", "rf.wwan": "1"}})).unwrap();
        assert_eq!(d.values.len(), 1);
        assert_eq!(d.values["vm.swappiness"], "60");
    }

    #[test]
    fn a_snapshot_that_is_not_clean_says_so_and_why() {
        let at = |v: Value, key: &str| { let d = parse_defaults(&v).unwrap(); (d.untouched(key), d.describe(key)) };
        let rec = |unclean: Value| json!({"clean": false, "kernel": "7.4", "unclean": unclean, "values": {}});
        assert!(at(json!({"clean": true, "values": {}}), "cpu.epp").1.contains("before TLP/Centurion"));
        // TLP ran first: only its own settings are in doubt.
        assert!(at(rec(json!(["tlp"])), "vm.swappiness").0);
        let (own, text) = at(rec(json!(["tlp"])), "cpu.epp");
        assert!(!own && text.contains("may be TLP's"));
        let (own, text) = at(rec(json!(["centurion", "tlp"])), "vm.swappiness");
        assert!(!own && text.contains("after Centurion"));
        // Records from before the reason was kept.
        let (own, text) = at(json!({"clean": false, "values": {}}), "vm.swappiness");
        assert!(!own && text.contains("not clean") && !text.contains("before TLP/Centurion"));
    }

    #[test]
    fn only_verified_restores_count_as_rollbacks() {
        // Two pressure events: A restored both times (1/1), B never (0/1), C only partly (1/2 files).
        let mut all = parse_outcomes(&json!({"A": {"applies": 2, "rollbacks": 0}}));
        let suspects = ["A".to_owned(), "B".to_owned(), "C".to_owned()];
        for _ in 0..2 { count_guard_event(&mut all, &suspects, &["A".to_owned()]); }
        assert_eq!(all["A"], Outcome { applies: 2, rollbacks: 2, pressure_events: 2, failed_restores: 0 });
        for k in ["B", "C"] { assert_eq!(all[k], Outcome { applies: 0, rollbacks: 0, pressure_events: 2, failed_restores: 2 }, "{k}"); }
        // An older file keeps its counts as they were.
        assert_eq!(parse_outcomes(&json!({"D": {"applies": 4, "rollbacks": 1}}))["D"], Outcome { applies: 4, rollbacks: 1, ..Default::default() });
    }
}
