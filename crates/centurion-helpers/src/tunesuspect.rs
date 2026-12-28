//! Which risky values were tried on this computer and how that ended: /var/lib/centurion/tune-risk.json.
//!
//!   {"v": 1, "model",
//!    "trying":    {"boot", "t", "keys": [[key, old, new], ..]} | null,
//!    "confirmed": [[key, value, boot?], ..],      "boot": confirmed in this boot, which has not ended cleanly yet
//!    "suspect":   [[key, value, t, boot?], ..]}   "boot": held back during this boot only
//!
//! tune-helper writes "trying" (synced to disk) before the first risky value of a trial, so the value has a name if the
//! computer freezes on it. centurion-boot-guard reads the record at the start of the next boot. After an unclean end the
//! values being tried become suspect, and those confirmed in that boot are held back once. Without the guard nobody
//! knows how a boot ended: what an earlier boot was trying then counts as suspect, what it confirmed stays confirmed.
//!
//! Only root writes the file. The shape is read by `tunerisk::Known` for `describe`.

use crate::tunerisk::{machine_model, risk, Risk, RECORD};
use crate::{bootguard, tune, tunehistory};
use serde_json::{json, Map, Value};

/// A preset that was filled with the whole state names every risky setting, so a few of them already hold 100 values.
const MAX_ROWS: usize = 256;
const MAX_BYTES: u64 = 64 * 1024;

#[derive(Clone, Debug, PartialEq)]
pub struct Trying { pub boot: String, pub t: u64, pub keys: Vec<(String, String, String)> }

#[derive(Clone, Debug, PartialEq)]
pub struct Confirmed { pub key: String, pub value: String, pub boot: Option<String> }

#[derive(Clone, Debug, PartialEq)]
pub struct Suspect { pub key: String, pub value: String, pub t: u64, pub boot: Option<String> }

#[derive(Clone, Debug, Default, PartialEq)]
pub struct Record { pub trying: Option<Trying>, pub confirmed: Vec<Confirmed>, pub suspect: Vec<Suspect> }

/// What the file says.
#[derive(Debug, PartialEq)]
pub enum Loaded {
    /// Never written: this computer had no such record before.
    Missing,
    /// There and unreadable. No risky value counts as confirmed.
    Damaged,
    /// Of another computer: nothing in it says anything about this one.
    Foreign,
    Known(Record),
}

/// How the boots before this one ended, as far as centurion-boot-guard knows.
pub struct Ends { pub current: String, pub watched: Option<String>, pub clean: Option<String> }

impl Ends {
    pub fn now() -> Ends {
        let guard = bootguard::read();
        let id = |name: &str| guard[name].as_str().map(str::to_owned);
        Ends { current: bootguard::boot_id(), watched: id("boot_id"), clean: id("clean_shutdown") }
    }
}

fn now() -> u64 { std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map_or(0, |d| d.as_secs()) }

pub fn parse(text: &str, model: &str) -> Loaded {
    fn decode(v: &Value) -> Option<Record> {
        let rows = |name: &str| v[name].as_array().filter(|a| a.len() <= 2 * MAX_ROWS);
        let word = |e: &Value, i: usize| e.get(i)?.as_str().map(str::to_owned);
        let boot = |e: &Value, i: usize| match e.get(i) { None | Some(Value::Null) => Some(None), Some(b) => b.as_str().map(|b| Some(b.to_owned())) };
        let trying = match v.get("trying")? {
            Value::Null => None,
            t => Some(Trying { boot: t["boot"].as_str()?.to_owned(), t: t["t"].as_u64()?, keys: t["keys"].as_array()?.iter()
                .map(|e| Some((word(e, 0)?, word(e, 1)?, word(e, 2)?))).collect::<Option<_>>()? }),
        };
        let confirmed = rows("confirmed")?.iter().map(|e| Some(Confirmed { key: word(e, 0)?, value: word(e, 1)?, boot: boot(e, 2)? })).collect::<Option<_>>()?;
        let suspect = rows("suspect")?.iter().map(|e| Some(Suspect { key: word(e, 0)?, value: word(e, 1)?, t: e.get(2)?.as_u64()?, boot: boot(e, 3)? })).collect::<Option<_>>()?;
        Some(Record { trying, confirmed, suspect })
    }
    let Ok(v) = serde_json::from_str::<Value>(text) else { return Loaded::Damaged };
    match (v["v"].as_u64(), v["model"].as_str()) {
        (Some(1), Some(m)) if m != model => Loaded::Foreign,
        (Some(1), Some(_)) => decode(&v).map_or(Loaded::Damaged, Loaded::Known),
        _ => Loaded::Damaged,
    }
}

pub fn load() -> Loaded {
    match crate::read_root_file(RECORD, MAX_BYTES) {
        Some(text) => parse(&text, &machine_model()),
        None if matches!(std::fs::symlink_metadata(RECORD), Err(e) if e.kind() == std::io::ErrorKind::NotFound) => Loaded::Missing,
        None => Loaded::Damaged,
    }
}

impl Record {
    pub fn to_json(&self, model: &str) -> Value {
        json!({"v": 1, "model": model,
            "trying": self.trying.as_ref().map(|t| json!({"boot": t.boot, "t": t.t, "keys": t.keys})),
            "confirmed": self.confirmed.iter().map(|c| match &c.boot { Some(b) => json!([c.key, c.value, b]), None => json!([c.key, c.value]) }).collect::<Vec<_>>(),
            "suspect": self.suspect.iter().map(|s| match &s.boot { Some(b) => json!([s.key, s.value, s.t, b]), None => json!([s.key, s.value, s.t]) }).collect::<Vec<_>>()})
    }

    pub fn save(&self) -> Result<(), String> {
        let mut kept = self.clone();
        // The oldest go first. The file has to stay below what `load` reads.
        let over = |n: usize| n.saturating_sub(MAX_ROWS);
        kept.confirmed.drain(..over(self.confirmed.len()));
        kept.suspect.drain(..over(self.suspect.len()));
        crate::secure_dir(crate::defaults::DIR)?;
        crate::write_root_file(RECORD, kept.to_json(&machine_model()).to_string().as_bytes())
    }

    pub fn confirmed(&self, key: &str, value: &str) -> bool { self.confirmed.iter().any(|c| c.key == key && c.value == value) }
    /// `boot`: the running one.
    pub fn suspect(&self, key: &str, value: &str, boot: &str) -> bool {
        self.suspect.iter().any(|s| s.key == key && s.value == value && s.boot.as_deref().map_or(true, |b| b == boot))
    }

    /// The trial of these values was kept. That also clears a suspicion.
    pub fn confirm(&mut self, values: &[(String, String)], boot: &str) {
        for (key, value) in values {
            self.suspect.retain(|s| (&s.key, &s.value) != (key, value));
            self.confirmed.retain(|c| (&c.key, &c.value) != (key, value));
            self.confirmed.push(Confirmed { key: key.clone(), value: value.clone(), boot: Some(boot.to_owned()) });
        }
    }

    /// Brings the record up to this boot. Returns the (key, old, new) rows that became suspect because the computer went
    /// down during their trial, and whether anything changed.
    pub fn settle(&mut self, ends: &Ends) -> (Vec<(String, String, String)>, bool) {
        if ends.current.is_empty() { return (Vec::new(), false); }
        let before = self.clone();
        let mut blamed = Vec::new();
        if self.trying.as_ref().is_some_and(|t| t.boot != ends.current) {
            blamed = self.trying.take().filter(|t| ends.clean.as_deref() != Some(t.boot.as_str())).map(|t| t.keys).unwrap_or_default();
        }
        for (key, _, value) in &blamed {
            self.confirmed.retain(|c| (&c.key, &c.value) != (key, value));
            self.suspect.retain(|s| (&s.key, &s.value) != (key, value));
            self.suspect.push(Suspect { key: key.clone(), value: value.clone(), t: now(), boot: None });
        }
        // Held back for one boot only.
        self.suspect.retain(|s| s.boot.as_deref().map_or(true, |b| b == ends.current));
        for c in &mut self.confirmed {
            if c.boot.as_deref() == Some(ends.current.as_str()) { continue; }
            let Some(boot) = c.boot.take() else { continue };
            // Only the boot the guard watched last can be judged (stability::on_boot goes by the same rule).
            if ends.watched.as_deref() == Some(boot.as_str()) && ends.clean.as_deref() != Some(boot.as_str()) {
                self.suspect.push(Suspect { key: c.key.clone(), value: c.value.clone(), t: now(), boot: Some(ends.current.clone()) });
            }
        }
        let changed = *self != before;
        (blamed, changed)
    }

    /// A clean shutdown: what was confirmed in this boot has proven itself, and nothing was being tried.
    fn close(&mut self, boot: &str) {
        if self.trying.as_ref().is_some_and(|t| t.boot == boot) { self.trying = None; }
        for c in &mut self.confirmed { if c.boot.as_deref() == Some(boot) { c.boot = None; } }
        self.suspect.retain(|s| s.boot.as_deref() != Some(boot));
    }
}

/// The first record of a computer: the risky values its stored presets hold already count as confirmed, or an update would
/// stop a setup that works. The startup preset comes last, so that it is the last to be dropped when there are too many.
pub fn migrated<'a>(presets: impl IntoIterator<Item = &'a Map<String, Value>>) -> Record {
    let mut r = Record::default();
    for (key, v) in presets.into_iter().flatten().filter(|(k, _)| risk(k) >= Risk::High) {
        // In the row's own spelling, as the apply compares it. A row that is absent right now keeps the stored one.
        let raw = v.as_str().map_or_else(|| v.to_string(), |s| s.trim().to_owned());
        let value = tune::find(key).and_then(|t| tune::validate(t, v).ok()).unwrap_or(raw);
        r.confirmed.retain(|c| (&c.key, &c.value) != (key, &value));
        r.confirmed.push(Confirmed { key: key.clone(), value, boot: None });
    }
    r
}

/// Root's view of the record, brought up to this boot. `presets` reads the stored ones, for a computer without a record.
/// None: damaged, so nothing is confirmed.
pub fn current(presets: impl FnOnce() -> Vec<Map<String, Value>>) -> Option<Record> {
    match load() {
        Loaded::Known(mut r) => {
            let (blamed, changed) = r.settle(&Ends::now());
            if changed && r.save().is_ok() { tell(&blamed); }
            Some(r)
        }
        Loaded::Missing => { let r = migrated(&presets()); let _ = r.save(); Some(r) }
        Loaded::Foreign => { let r = Record::default(); let _ = r.save(); Some(r) }
        Loaded::Damaged => None,
    }
}

/// A line in the history, once: the computer went down while these were being tried.
fn tell(blamed: &[(String, String, String)]) {
    if blamed.is_empty() { return; }
    let failed: Vec<Value> = blamed.iter().map(|(k, old, new)| json!({"key": k, "tried": new, "now": tune::find(k).and_then(tune::reading), "old": old, "code": "suspect"})).collect();
    let keys: Vec<&String> = blamed.iter().map(|(k, _, _)| k).collect();
    let _ = tunehistory::append(&json!({"t": now(), "boot": bootguard::boot_id(), "op": "crash", "source": "trial", "preset": null,
        "ok": false, "changes": [], "refused": keys, "failed": failed}));
}

/// centurion-boot-guard at the start of a boot, before the guard is armed for it. Returns messages for the boot log.
pub fn on_boot() -> Vec<String> {
    let Loaded::Known(mut r) = load() else { return Vec::new() };
    let (blamed, changed) = r.settle(&Ends::now());
    if !changed { return Vec::new(); }
    if let Err(e) = r.save() { return vec![format!("the record of risky settings was not saved: {e}")]; }
    tell(&blamed);
    if blamed.is_empty() { return Vec::new(); }
    vec![format!("the computer went down while these settings were being tried; they are not applied by themselves any more: {}",
                 blamed.iter().map(|(k, _, v)| format!("{k}={v}")).collect::<Vec<_>>().join(" "))]
}

/// centurion-boot-guard at a clean shutdown.
pub fn on_shutdown() {
    if let Loaded::Known(mut r) = load() {
        let before = r.clone();
        r.close(&bootguard::boot_id());
        if r != before { let _ = r.save(); }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn own(v: &[(&str, &str)]) -> Vec<(String, String)> { v.iter().map(|(a, b)| ((*a).into(), (*b).into())).collect() }
    fn ends(current: &str, watched: Option<&str>, clean: Option<&str>) -> Ends {
        Ends { current: current.into(), watched: watched.map(str::to_owned), clean: clean.map(str::to_owned) }
    }
    fn trying(boot: &str) -> Record {
        Record { trying: Some(Trying { boot: boot.into(), t: 1, keys: vec![("clock.source".into(), "tsc".into(), "hpet".into())] }), ..Default::default() }
    }

    #[test]
    fn a_value_tried_in_a_boot_that_died_is_suspect() {
        let mut r = trying("a");
        r.confirm(&own(&[("clock.source", "hpet")]), "0");
        let (blamed, changed) = r.settle(&ends("b", Some("a"), Some("0")));
        assert_eq!((blamed.len(), changed), (1, true));
        assert!(r.suspect("clock.source", "hpet", "b") && !r.confirmed("clock.source", "hpet") && r.trying.is_none());
        assert!(!r.suspect("clock.source", "tsc", "b"));
        // It stays so in every later boot, until a trial of it is kept.
        r.settle(&ends("c", Some("b"), Some("b")));
        assert!(r.suspect("clock.source", "hpet", "c"));
        r.confirm(&own(&[("clock.source", "hpet")]), "c");
        assert!(!r.suspect("clock.source", "hpet", "c") && r.confirmed("clock.source", "hpet"));
    }

    #[test]
    fn a_clean_end_or_the_same_boot_blames_nobody() {
        let mut r = trying("a");
        assert_eq!(r.settle(&ends("a", Some("a"), None)), (vec![], false));
        assert!(r.trying.is_some());
        assert_eq!(r.settle(&ends("b", Some("a"), Some("a"))), (vec![], true));
        assert_eq!(r, Record::default());
        let mut r = trying("a");
        r.close("a");
        assert_eq!(r, Record::default());
        // Without the guard nobody knows how the boot ended.
        assert_eq!(trying("a").settle(&ends("b", None, None)).0.len(), 1);
    }

    #[test]
    fn a_value_confirmed_in_a_boot_that_died_is_held_back_once() {
        let mut r = Record::default();
        r.confirm(&own(&[("cpu.smt", "off")]), "a");
        assert_eq!(r.settle(&ends("b", Some("a"), None)), (vec![], true));
        assert!(r.suspect("cpu.smt", "off", "b") && r.confirmed("cpu.smt", "off"));
        // The guard is armed for this boot now: asking again changes nothing.
        assert!(!r.settle(&ends("b", Some("b"), None)).1);
        r.settle(&ends("c", Some("b"), None));
        assert!(!r.suspect("cpu.smt", "off", "c") && r.confirmed("cpu.smt", "off"));
        // Not judged: a clean end, and a boot that nobody watched.
        for e in [ends("b", Some("a"), Some("a")), ends("b", Some("x"), None), ends("b", None, None)] {
            let mut r = Record::default();
            r.confirm(&own(&[("cpu.smt", "off")]), "a");
            r.settle(&e);
            assert_eq!((r.suspect.len(), &r.confirmed[0].boot), (0, &None));
        }
    }

    #[test]
    fn the_file_round_trips_and_half_a_file_confirms_nothing() {
        let mut r = trying("a");
        r.confirm(&own(&[("cpu.smt", "off")]), "a");
        r.confirmed.push(Confirmed { key: "clock.source".into(), value: "tsc".into(), boot: None });
        r.suspect.push(Suspect { key: "rf.wlan".into(), value: "0".into(), t: 7, boot: None });
        r.suspect.push(Suspect { key: "rf.wlan".into(), value: "1".into(), t: 7, boot: Some("a".into()) });
        let text = r.to_json("M").to_string();
        assert_eq!(parse(&text, "N"), Loaded::Foreign);
        for bad in ["", "{", "{}", &text[..text.len() / 2], &text.replace("\"v\":1", "\"v\":2"), &text.replace("[\"clock.source\",\"tsc\"]", "[\"clock.source\"]")] {
            assert_eq!(parse(bad, "M"), Loaded::Damaged, "{bad}");
        }
        // The describe reads the same file.
        let known = crate::tunerisk::Known::parse(&text, "M");
        assert_eq!(known.confirmed.len(), 2);
        assert_eq!(known.suspect[0], ("rf.wlan".into(), "0".into()));
        assert_eq!(parse(&text, "M"), Loaded::Known(r));
    }

    #[test]
    fn stored_presets_count_as_confirmed_once() {
        let preset = |v: Value| v.as_object().unwrap().clone();
        let r = migrated(&[preset(json!({"vm.overcommit_memory": "1", "vm.swappiness": "10"})), preset(json!({"vm.overcommit_memory": 1, "net.busy_poll": 50}))]);
        let mut all: Vec<_> = r.confirmed.iter().map(|c| (c.key.as_str(), c.value.as_str())).collect();
        all.sort_unstable();
        assert_eq!(all, [("net.busy_poll", "50"), ("vm.overcommit_memory", "1")]);
        assert!(r.confirmed.iter().all(|c| c.boot.is_none()));
    }
}
